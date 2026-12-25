// Host end of the spectating front end (online/client/spectating/spectate_ui.h, documentation/online/spectate-ui.md).

#include "online/client/spectating/spectate_ui.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <rex/hook.h>
#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/social/chat.h"
#include "online/client/match/forfeit.h"
#include "online/client/match/live_score.h"
#include "online/client/profile/account.h"
#include "online/client/spectating/observer.h"
#include "online/client/spectating/spectate_ui_assets.h"

namespace nhl::spectate_ui {
namespace {

std::mutex g_mutex;
bool g_was_pending = false;  // under g_mutex: the last state served had a Watch join pending
bool g_failed = false;       // under g_mutex: a Watch join ended without spectating, not yet shown
// The last state movie built, reused while the state stays the same (opens come every second).
nhl::branding::SpectateState g_last;
std::shared_ptr<const std::vector<uint8_t>> g_last_movie;
std::string g_notice;  // under g_mutex: the last notice text served
int g_notice_id = 0;   // under g_mutex: grows with each new text
// When overlay_0 (the match scorebug) last loaded the state, in steady-clock ms.
std::atomic<int64_t> g_hud_at{INT64_MIN / 2};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

nhl::branding::SpectateState Current() {
  nhl::branding::SpectateState s;
  // A spectator who took a position (midjoin) is a player: no spectating tag or menus.
  // A match that ended under them is still left by the spectator's script (observer_session.cpp).
  s.on = (nhl::observer::Active() && !nhl::midjoin::Playing()) || nhl::observer::Leaving();
  s.catching = s.on && nhl::observer::CatchingUp();
  s.leave = nhl::observer::Leaving();
  s.camera = s.on ? nhl::observer::CameraPreset() : 0;
  // Players see their watchers; a spectator's own menu shows none.
  s.watchers = s.on ? 0 : std::max(0, nhl::observer::WatchersOnThisGame());
  s.pending = nhl::observer::RemoteSpectatePending();
  s.go = nhl::observer::GoToMatch() && nhl::midjoin::SetupChecked();
  // Joining the match from the spectator's pause menu (online/client/spectating/seat_request.cpp).
  if (s.on) {
    const nhl::midjoin::SeatView seats = nhl::midjoin::Seats();
    s.open = seats.open;
    s.seat = seats.asked;
    s.seat_state = seats.state;
    using V = nhl::midjoin::SeatView;
    s.join_menu = std::find(s.open.begin(), s.open.end(), true) != s.open.end() &&
                  seats.state != V::kHeld && seats.state != V::kJoining;
    s.join_cancel = seats.state == V::kAsked || seats.state == V::kHeld;
    if (seats.pick >= 0) {
      s.legend = 2, s.legend_arg = seats.pick;
      s.legend_team = seats.pick / 6;
      s.legend_humans = nhl::midjoin::TeamHumans()[seats.pick / 6];
    }
    else if (seats.state != V::kNone) s.legend = 2 + seats.state, s.legend_arg = seats.asked;
    else if (s.join_menu) s.legend = 9;
    // Joined from the game browser into a match with every position taken: watching, and the
    // chooser opens by itself once one frees up (OfferChooser).
    else if (seats.full && !nhl::observer::FromWebsiteWatch()) s.legend = 7;
    else s.legend = 8;
  }
  // A Watch join that stopped pending without spectating failed (60 s, or a game joined
  // without RSOBS): shown once. Not when the game itself said so: a box over its own has no text, and
  // "Joining game session..." stood over it for a minute (run me1 2026-12-21).
  if (g_was_pending && !s.pending && !s.on && !nhl::observer::TakeRefused()) g_failed = true;
  g_was_pending = s.pending;
  s.failed = g_failed;
  g_failed = false;
  std::string title;
  const std::string text = nhl::chat::UpdateNotice(&title);
  const std::string notice = text.empty() ? "" : title + ": " + text;
  if (notice != g_notice && !notice.empty()) ++g_notice_id;
  g_notice = notice;
  s.notice = notice;
  s.notice_id = notice.empty() ? 0 : g_notice_id;
  s.forfeit = !s.on && nhl::forfeit::Get().allowed;
  return s;
}

// "fe\ion\game\rinkside\rscmd_cam0.big" -> "cam0"; "" for other files.
std::string Command(const std::string &lower) {
  constexpr std::string_view kDir = "rinkside\\rscmd_", kExt = ".big";
  const size_t at = lower.find(kDir);
  if (at == std::string::npos || lower.size() < at + kDir.size() + kExt.size() ||
      lower.compare(lower.size() - kExt.size(), kExt.size(), kExt) != 0)
    return {};
  return lower.substr(at + kDir.size(), lower.size() - kExt.size() - at - kDir.size());
}

void Run(const std::string &command) {
  if (command == "notice") {  // the scorebug put the notice in its drop-down
    std::lock_guard lock(g_mutex);
    REXLOG_INFO("[native-notice] scorebug shows notice {}: {}", g_notice_id, g_notice);
    return;
  }
  if (command == "forfeit") {  // the pause menu's Forfeit, confirmed (online/client/match/forfeit.h)
    REXLOG_INFO("[spectate-ui] forfeit");
    nhl::forfeit::Start();
    return;
  }
  if (!nhl::observer::Active()) {
    REXLOG_WARN("[spectate-ui] {} ignored: not spectating", command);
    return;
  }
  REXLOG_INFO("[spectate-ui] {}", command);
  if (command.size() == 4 && command.starts_with("cam") && command[3] >= '0' && command[3] < '0' + nhl::observer::kCameraPresets)
    nhl::observer::SetCameraPreset(command[3] - '0');
  else if (command == "next")
    nhl::observer::NextFollowPlayer(1);
  else if (command == "prev")
    nhl::observer::NextFollowPlayer(-1);
  else if (command == "leave")
    nhl::observer::RequestLeave();
  else if (command == "seatx")  // withdraw the request
    nhl::midjoin::AskSeat(-1);
  else if (command.size() > 4 && command.size() <= 6 && command.rfind("seat", 0) == 0 &&
           std::all_of(command.begin() + 4, command.end(), [](char c) { return std::isdigit(uint8_t(c)); }))
    nhl::midjoin::AskSeat(std::stoi(command.substr(4)));  // seat0..seat11
}

// Apt lists every loaded movie by name (sub_824963E8 finds one), and loadMovie (sub_82497A98)
// reuses a listed one. A movie leaves the list only once its last clip lets go, and that
// release is deferred past the next load, which finds it again: rsstate and each rscmd_*
// were opened once a launch. For those names both of loadMovie's searches miss (the loaded
// lookup sub_824968A8 and the get-or-create sub_82496950), so every load opens the file.
// The new entry goes to the list's head, so later finds by name reach it; old ones leave
// as their clips let go.
thread_local bool t_fresh = false;

// r5 of the searches: the name, an Apt string handle (u16 refs, u16 length, chars at +8).
bool Ours(uint8_t *base, uint32_t handle) {
  const uint32_t s = REX_LOAD_U32(handle);
  const uint16_t n = REX_LOAD_U16(s + 2);
  const uint8_t *chars = base + s + 8 + REX_PHYS_HOST_OFFSET(s + 8);
  std::string name(reinterpret_cast<const char *>(chars), std::min<uint16_t>(n, 260));
  std::transform(name.begin(), name.end(), name.begin(),
                 [](unsigned char c) { return char(c == '\\' ? '/' : std::tolower(c)); });
  return name.find("rinkside/rs") != std::string::npos;
}

}  // namespace

REX_HOOK_RAW(sub_824968A8) {
  t_fresh = Ours(base, ctx.r5.u32);
  __imp__sub_824968A8(ctx, base);
  t_fresh = false;
}

REX_HOOK_RAW(sub_82496950) {
  t_fresh = Ours(base, ctx.r5.u32);
  __imp__sub_82496950(ctx, base);
  t_fresh = false;
}

REX_HOOK_RAW(sub_824963E8) {
  if (!t_fresh) return __imp__sub_824963E8(ctx, base);
  REX_STORE_U32(ctx.r3.u32, 0);  // not found; r3 stays the out pointer, as the original returns
}

std::shared_ptr<const std::vector<uint8_t>> ServeAsset(std::string_view path) {
  if (path.size() < 20) return nullptr;
  std::string lower(path);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return char(c == '/' ? '\\' : std::tolower(c)); });
  if (lower.find("rinkside\\rs") == std::string::npos) return nullptr;
  const bool hud = lower.ends_with("rinkside\\rshud.big");
  if (hud) g_hud_at.store(NowMs(), std::memory_order_relaxed);
  if (hud || lower.ends_with("rinkside\\rsstate.big")) {
    std::lock_guard lock(g_mutex);
    const auto state = Current();
    if (!g_last_movie || !(state == g_last)) {
      auto movie = nhl::branding::SpectateStateMovie(state);
      if (!movie) return nullptr;  // the file on disk: nothing on, nothing pending
      REXLOG_INFO("[spectate-ui] menus told: on {} go {} catching {} pending {} failed {} watchers {} cam {} notice {} "
                  "forfeit {}",
                  state.on, state.go, state.catching, state.pending, state.failed, state.watchers, state.camera,
                  state.notice_id, state.forfeit);
      g_last = state;
      g_last_movie = std::move(movie);
    }
    return g_last_movie;
  }
  if (const std::string command = Command(lower); !command.empty()) Run(command);
  return nullptr;  // the inert movie on disk
}

bool JoinCardNow(JoinCard* out) {
  static bool covered = false;  // render thread only
  const bool cover = nhl::observer::Active() && !nhl::midjoin::Playing() && nhl::observer::CatchingUp();
  if (cover != covered) {
    covered = cover;
    REXLOG_INFO("[join-card] catch-up cover {}", cover ? "on" : "off");  // rigs: otp_match.ps1
  }
  if (!nhl::observer::Active() || nhl::midjoin::Playing()) return false;
  const bool joining = nhl::midjoin::WantsSeat() || !nhl::observer::FromWebsiteWatch();
  out->cover = cover;
  out->lines.clear();
  const nhl::midjoin::SeatView seats = nhl::midjoin::Seats();
  using V = nhl::midjoin::SeatView;
  static constexpr const char* kPosition[6] = {"Goalie", "Left Defense", "Right Defense",
                                               "Left Wing", "Center",       "Right Wing"};
  auto seat = [](int i) {
    return i < 0 || i >= 12 ? std::string("that position") : std::string(i / 6 ? "Away " : "Home ") + kPosition[i % 6];
  };
  out->chooser = {};
  if (seats.pick >= 0 && seats.pick < 12) {
    out->title = "Join the match";
    auto& c = out->chooser;
    c.on = true;
    c.open = seats.open;
    c.pick = seats.pick;
    c.humans = nhl::midjoin::TeamHumans();
    if (c.humans[0] + c.humans[1] == 0) c.humans = {-1, -1};  // this copy still loads the match
    c.names = nhl::midjoin::SeatNames();
    c.self = nhl::account::Username();
    // The score: the players' boards from the match server while this copy still replays the match behind
    // them, then this copy's own board. That one is off the screen in an intermission (run t1: no logos,
    // no score), where the server's serves, else the last one shown.
    static std::chrono::steady_clock::time_point asked;
    if (const auto now = std::chrono::steady_clock::now(); now - asked > std::chrono::seconds(5)) {
      asked = now;
      nhl::account::RefreshLiveGames();
    }
    static uint64_t board_game = 0;
    static nhl::live_score::Board last;
    const uint64_t game = nhl::chat::GameId();
    if (std::exchange(board_game, game) != game) last = {};
    std::optional<nhl::live_score::Board> board;
    if (!cover) board = nhl::live_score::Shown();
    if (!board)
      for (const auto& g : nhl::account::GetLiveGames().games)
        if (g.id == std::to_string(game) && !g.score.away.empty())
          board = {g.score.away, g.score.home, g.score.away_score, g.score.home_score, g.score.period, g.score.clock};
    if (!board) board = nhl::live_score::Shown();
    if (board) last = *board;
    c.away = last.away, c.home = last.home, c.period = last.period, c.clock = last.clock;
    c.away_score = last.away_score, c.home_score = last.home_score;
  } else {
    switch (seats.state) {
      case V::kAsked:
        out->title = "Asking for " + seat(seats.asked) + "...";
        out->lines = {"BACK  Cancel"};
        break;
      // The same words for both: which joiner Blaze has announced is nothing to a player.
      case V::kHeld:
      case V::kJoining:
        out->title = "Joining as " + seat(seats.asked);
        out->lines = {"You play from the next faceoff"};
        break;
      case V::kRefused:
        out->title = "That position is no longer open";
        out->lines = {"BACK  Choose another"};
        break;
      case V::kNone:
        if (seats.full && joining) {
          out->title = "Match full";
          out->lines = {"Watching until a position opens"};
        } else if (!out->cover) {
          return false;
        }
        break;
    }
  }
  if (out->cover) {
    // The choice (if any) stays on the card; the heading says what the wait is.
    const int left = nhl::observer::CatchUpSecondsLeft();
    static int logged = -1;
    if (left != logged) REXLOG_INFO("[join-card] {} s to go", logged = left);  // rigs: otp_match.ps1
    if (!out->title.empty()) out->lines.insert(out->lines.begin(), out->title);
    out->title = joining ? "Joining the match" : "Catching up to live play";
    out->lines.push_back(left > 1   ? fmt::format("Catching up: about {} s to go", left)
                         : left == 1 ? "Almost there..."
                                     : "Loading the match...");
  }
  return true;
}

bool HudShowsNotices() { return NowMs() - g_hud_at.load(std::memory_order_relaxed) < 3000; }

}  // namespace nhl::spectate_ui
