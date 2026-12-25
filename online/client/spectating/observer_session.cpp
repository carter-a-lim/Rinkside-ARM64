// Observer on/off switch (contract C8) and the front end's spectator API (contract C9).
//
// Two ways in:
// - NHL_OBSERVER=1 at start-up (the launcher and website path): on from the start, the stream
//   starts at once from NHL_OBSERVER_TOKEN / NHL_OBSERVER_STREAM, observer_walk.cpp walks the
//   menus, and the first game joined is the observer's.
// - In a game already running: a player joins a live relay game that allows spectators; Blaze
//   sends a spectator-only NotifyGameSetup whose game attributes carry RSOBS (the stream token),
//   RSREL (the relay stream address), RSDLY and RSMODE. The network pump hook
//   (online/client/social/chat_hooks.cpp -> online/client/match/match_rules.cpp) hands over the current game every pump;
//   the first pump that shows RSOBS turns the role on. HYPOTHESIS: the game is in the SDK
//   GameManager's registry from the pump that handles NotifyGameSetup, ahead of the online
//   setup's comm creation (setup state 0, sub_83214580). No walk: the user is in the menus.
// Either way, leaving that game (the registry shows none, or another one) turns the role off:
// the stream closes, the clock goes back to x1, role and camera state reset (the feeder resets
// at the next StartMatch anyway) and every hook calls through again.
//
// RequestLeave quits by the pause menu's own route, from the match's script. When that does not take it out, it
// uses paths the game already has, on this copy only (nothing it does is sent):
// - in the match, the feeder pushes one record that drops every player, so the stock drop
//   handler (sub_83146CE8 -> sub_831423E0) finds no humans left, ends the match (QM+0x40,
//   comm shut) and the game leaves as when every opponent disconnects;
// - before the match, setup stops waiting (the observer's setup window closes), so the stock
//   timeouts fail setup (state 9) and the game leaves by its stock failed-setup path.
// HYPOTHESIS for both: that end-of-match and failed-setup flows take this copy out of the
// Blaze game (a RemovePlayer of itself, which C8 allows) and back to the menus. The native under
// Apt's _LeaveSession would be the direct way; its address was not found statically.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <deque>
#include <string>

#include <rex/logging.h>

#include "shared/performance/frame_pacing.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "online/client/spectating/team_records.h"
#include "online/client/network/online.h"

namespace {


const bool g_env = [] {
  const char* v = std::getenv("NHL_OBSERVER");
  return v && std::strcmp(v, "1") == 0;
}();

std::atomic<bool> g_active{g_env};
// RequestLeave's time. The match's script then quits as the pause menu does (spectate_ui_assets.inc, "leave");
// past kMenuLeaveMs, or before the match is up, LeaveRequested starts the way out below.
std::atomic<int64_t> g_leave_at{0};
constexpr int64_t kMenuLeaveMs = 8000;
// The script looks once a second and says when it has quit; the game's own quit follows at once.
std::atomic<bool> g_quit{false}, g_script_quit{false};
std::atomic<int64_t> g_match_ms{0};  // the match's state last ran (sub_829EE838)
std::atomic<int> g_delay{-1}, g_watchers{0};
std::atomic<uint32_t> g_behind{0};
std::atomic<int> g_left{-1};  // CatchUpSecondsLeft
std::mutex g_mutex;
nhl::observer::SpectateSession g_session{g_env};
std::string g_mode = [] {  // under g_mutex
  const char* v = g_env ? std::getenv("NHL_OBSERVER_MODE") : nullptr;
  return std::string(v ? v : "");
}();

// The stream should be up before this copy's DirtySDK link reaches the relay, which admits
// it only after the hello.
const bool g_stream = [] {
  if (!g_env) return false;
  const char* token = std::getenv("NHL_OBSERVER_TOKEN");
  const char* relay = std::getenv("NHL_OBSERVER_STREAM");
  nhl::observer::StartStream(token ? token : "", relay ? relay : "", true);
  return true;
}();

int Number(const std::string& s, int none) { return s.empty() ? none : std::atoi(s.c_str()); }

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Remote spectate (RequestSpectate).
constexpr int64_t kPumpFreshMs = 5000;      // the Blaze pump ran this recently: signed in
constexpr int64_t kPendingLimitMs = 60000;  // a join that shows nothing by then failed
std::atomic<uint32_t> g_game{0};            // the pump's current Blaze game
std::atomic<int64_t> g_pump_ms{INT64_MIN / 2};
std::atomic<bool> g_pending{false};
std::atomic<bool> g_refused{false};  // RemoteSpectateRefused
std::atomic<int64_t> g_pending_since{0};
std::atomic<bool> g_go{false};  // the joined game's RSGO
std::atomic<bool> g_from_watch{false};  // this spectating began with the website's Watch
std::atomic<uint16_t> g_relay_port{0};  // the current game's RSREL port

// A match that ended (or whose game closed) under a spectator: nothing takes their copy out of it, which has no
// end screens of its own. It leaves by itself once they have seen the end (LeaveEnded).
constexpr int64_t kSeeEndMs = 8000;
std::atomic<int64_t> g_ended_at{0};
std::atomic<int64_t> g_watched_end{0};  // the same moment, kept for the box that follows (WatchEnded)

// The game turns a spectator's local pad off (sub_8314DAE0: NhlLocal + 432 = 0) and never on again: without this the
// menus after the match take no button.
void LocalPadOn() {
  auto* kernel = REX_KERNEL_STATE();
  uint8_t* base = kernel && kernel->memory() ? kernel->memory()->virtual_membase() : nullptr;
  if (!base) return;
  if (const uint32_t local = REX_LOAD_U32(0x83D18BEC)) REX_STORE_U8(local + 432, 1);
}

// Off for this game; the caller holds g_mutex.
void TurnOff(const char* why) {
  g_session.Stopped();
  if (!g_active.exchange(false)) return;
  REXLOG_WARN("[observer] off: {}", why);
  nhl::observer::StopStream();
  nhl::observer::NormalSpeed();
  nhl::observer::ResetCamera();
  LocalPadOn();
  g_behind.store(0);
  g_left.store(-1);
}

}  // namespace

namespace nhl::observer {

bool On() { return g_active.load(std::memory_order_relaxed); }

bool WatchEnded() {
  const int64_t at = g_watched_end.load();
  return at && NowMs() - at < 60000;
}

void Abort(const char* why) {
  std::lock_guard lock(g_mutex);
  TurnOff(why);
}

void OnGame(uint32_t game, const std::function<std::string(const char*)>& attribute) {
  g_watchers.store(game ? Number(attribute("RSWCH"), 0) : 0, std::memory_order_relaxed);
  if (game) {
    const std::string league = attribute("MudCompetitionId");
    NoteOwnTeams(attribute("OSDK_gameMode") == "6" || (!league.empty() && league != "0"));
  }
  const bool go = game && attribute("RSGO") == "1";
  if (g_go.exchange(go, std::memory_order_relaxed) != go) {
    if (go) nhl::midjoin::GoComes();
    REXLOG_INFO("[observer] RSGO {}", go);
  }
  const std::string rel = game ? attribute("RSREL") : "";
  const size_t colon = rel.rfind(':');
  const uint16_t port = colon == std::string::npos ? 0 : uint16_t(std::atoi(rel.c_str() + colon + 1));
  if (g_relay_port.exchange(port, std::memory_order_relaxed) != port) REXLOG_INFO("[observer] relay port {}", port);
  g_game.store(game, std::memory_order_relaxed);
  g_pump_ms.store(NowMs(), std::memory_order_relaxed);
  std::lock_guard lock(g_mutex);
  const std::string token = game ? attribute("RSOBS") : "";
  const bool from_watch = game && g_pending.load();
  if (game && g_pending.load()) {
    g_pending.store(false);
    REXLOG_INFO("[observer] remote spectate: game {:08X} joined {}", game,
                token.empty() ? "as a player's game without RSOBS: not spectating" : "to spectate");
  }
  switch (g_session.Update(game, !token.empty())) {
    case SpectateSession::kStart: {
      const std::string relay = attribute("RSREL"), mode = attribute("RSMODE");
      if (relay.empty()) {
        REXLOG_ERROR("[observer] game {:08X} has RSOBS but no RSREL: not spectating", game);
        g_session.Stopped();
        return;
      }
      g_ended_at.store(0);
      ResetRole();
      nhl::midjoin::ResetSeats();
      nhl::midjoin::ForgetHumans();
      StartInput();
      g_from_watch.store(from_watch);
      g_mode = mode;
      g_leave_at.store(0);
      g_delay.store(Number(attribute("RSDLY"), -1));
      g_active.store(true);
      // RSREL's port at the address this copy's game reaches the relay on (XNetServerToInAddr:
      // the Blaze server's), as its DirtySDK link and players' checkpoints do. RSREL names the
      // provider's own address, which a copy on the provider's network may not reach (watch-3).
      const uint32_t server = nhl::online::ServerAddr();  // network order
      const uint8_t* ip = reinterpret_cast<const uint8_t*>(&server);
      const std::string stream = server ? std::to_string(ip[0]) + "." + std::to_string(ip[1]) + "." +
                                              std::to_string(ip[2]) + "." + std::to_string(ip[3]) + ":" +
                                              std::to_string(RelayPort())
                                        : relay;
      StartStream(token, stream, false);
      REXLOG_INFO("[observer] spectating game {:08X} ({}, delay {} s), stream {}", game, mode.empty() ? "?" : mode,
                  g_delay.load(), stream);
      break;
    }
    case SpectateSession::kStop:
      if (On() && !nhl::midjoin::Playing() && !g_leave_at.load() && NowMs() - g_match_ms.load() < 2000) {
        g_ended_at.store(NowMs());
        g_watched_end.store(NowMs());
      }
      TurnOff("left the game");
      g_leave_at.store(0);
      g_delay.store(-1);
      break;
    case SpectateSession::kNothing:
      break;
  }
}

std::string Mode() {
  std::lock_guard lock(g_mutex);
  return g_mode;
}

bool LeaveRequested() {
  const int64_t at = g_leave_at.load(std::memory_order_relaxed);
  return On() && at && NowMs() - at > kMenuLeaveMs;
}
bool Leaving() { return (On() || g_ended_at.load(std::memory_order_relaxed)) && g_leave_at.load(std::memory_order_relaxed) != 0; }

// Of a match that ended: true once this copy quits it, by the script or, when that never answers, without it.
static bool LeaveEnded(int64_t ended, int64_t now) {
  if (now - ended < kSeeEndMs) return false;
  if (!g_leave_at.load()) {
    g_script_quit.store(false);
    g_leave_at.store(now);
    REXLOG_INFO("[observer] the match has ended: leaving it");
  }
  if (!g_script_quit.load() && now - g_leave_at.load() < kMenuLeaveMs) return false;
  g_ended_at.store(0);
  g_leave_at.store(0);
  return true;
}

bool TakeQuit() {
  const int64_t now = NowMs();
  g_match_ms.store(now, std::memory_order_relaxed);
  if (const int64_t ended = g_ended_at.load(std::memory_order_relaxed)) return LeaveEnded(ended, now);
  return Leaving() && g_script_quit.load(std::memory_order_relaxed) && !LeaveRequested() && !g_quit.exchange(true);
}
void ScriptQuit() { g_script_quit.store(true); }

// The wait a joiner sees: how fast the replay gained on live play over the last seconds says how
// long the rest takes. The match time behind (until 2026-12-20) said neither, and rose while the
// copy loaded.
void NoteBehind(uint32_t ticks) {
  struct Sample {
    int64_t ms;
    uint32_t ticks;
  };
  static std::deque<Sample> seen;  // the feeder's thread
  static double left = -1;
  const uint32_t was = g_behind.exchange(ticks, std::memory_order_relaxed);
  const int64_t now = NowMs();
  // A jump either way (the starting checkpoint, an intermission) says nothing about the replay's speed.
  // The number stands (run d1: it went from 1 s to 7 after an intermission, f1: from 1 to 10).
  if (ticks + 200 < was || ticks > was + 200) {
    REXLOG_INFO("[observer] {} records behind, was {}", ticks, was);
    seen.clear();
  }
  if (!ticks && left >= 0) {  // live, or a new match (ResetFeed)
    REXLOG_INFO("[observer] caught up");
    seen.clear();
    left = -1;
    g_left.store(-1);
  }
  if (!seen.empty() && now - seen.back().ms < 200) return;
  const double step = seen.empty() ? 0 : double(now - seen.back().ms) / 1000;
  seen.push_back({now, ticks});
  while (now - seen.front().ms > 8000) seen.pop_front();
  const double span = double(now - seen.front().ms) / 1000;
  const double gained = double(seen.front().ticks) - double(ticks);
  // Held or loading: the last number stands. None before 2 s: the first ones are the fastest (run p1:
  // 15 s said for 34).
  if (span < (left < 0 ? 2 : 0.5) || gained < 2) return;
  // The replay's first second is slow, and its speed alone gave 49 s for a wait of 11 (run t1b). So
  // the measured speed is averaged with half a second of a usual one (100 records a second, runs t1b-t4; more of it
  // said 6 s for 23 on a computer that gains 22 a second, run f1).
  const double estimate = std::max(0.0, double(ticks) - 30) / ((gained + 50) / (span + 0.5));
  // It counts down with the clock and drifts towards the newest estimate: always down, slower when
  // the wait turns out longer (at 0.4 of the clock) and faster when shorter (at most 3 times).
  const double due = left - step;
  left = left < 0 ? estimate : std::clamp(due + 0.2 * (estimate - due), left - 3 * step, left - 0.4 * step);
  g_left.store(std::max(1, int(left + 0.5)));
}

// C9.
bool Active() { return On(); }
uint32_t BehindTicks() { return On() ? g_behind.load(std::memory_order_relaxed) : 0; }
int CatchUpSecondsLeft() { return On() ? g_left.load(std::memory_order_relaxed) : -1; }
int DelaySeconds() { return On() ? g_delay.load(std::memory_order_relaxed) : -1; }
int WatchersOnThisGame() { return g_watchers.load(std::memory_order_relaxed); }
const char* LiveGamesHint() { return nullptr; }

SpectateRequest RequestSpectate(uint64_t gameId) {
  if (!nhl::online::Enabled() || NowMs() - g_pump_ms.load() > kPumpFreshMs) return SpectateRequest::NotOnline;
  if (On() || g_game.load() || nhl::frame_pacing::InGameplay() || g_pending.load()) return SpectateRequest::Busy;
  if (gameId == 0 || gameId > 0xFFFFFFFFull) return SpectateRequest::Failed;  // Blaze 3 game ids are 32-bit
  g_pending_since.store(NowMs());
  g_refused.store(false);
  g_pending.store(true);
  nhl::online::AcceptGameInvite(uint32_t(gameId));
  return SpectateRequest::Started;
}

bool GoToMatch() { return On() && g_go.load(std::memory_order_relaxed); }

bool FromWebsiteWatch() { return g_from_watch.load(std::memory_order_relaxed); }

uint16_t RelayPort() { return g_relay_port.load(std::memory_order_relaxed); }

void RemoteSpectateRefused() {
  if (g_pending.exchange(false)) g_refused.store(true);
}
bool TakeRefused() { return g_refused.exchange(false); }

bool RemoteSpectatePending() {
  if (!g_pending.load()) return false;
  if (NowMs() - g_pending_since.load() <= kPendingLimitMs) return true;
  if (g_pending.exchange(false)) REXLOG_WARN("[observer] remote spectate: no game joined in 60 s");
  return false;
}

void RequestLeave() {
  if (!On() || g_leave_at.load()) return;
  g_quit.store(false);
  g_script_quit.store(false);
  g_leave_at.store(NowMs() - g_match_ms.load() < 2000 ? NowMs() : NowMs() - 2 * kMenuLeaveMs);
  REXLOG_INFO("[observer] leave requested");
  NormalSpeed();
}

}  // namespace nhl::observer

// Every state of the match runs this first (r3 the state). A player's Exit sets their 0x40 menu bit, which comes
// back to every copy in the next record; on theirs the state then calls sub_829EEA90: the network session left,
// "ended by" set to this player (so no "opponent left" popup, *0x83BCEB94 +164) and the match closed. A
// spectator sends no records, so it is called here, once the script has closed the match's screens.
REX_EXTERN(__imp__sub_829EE838);
REX_EXTERN(sub_829EEA90);
extern "C" REX_FUNC(sub_829EE838) {
  const uint32_t state = ctx.r3.u32;
  __imp__sub_829EE838(ctx, base);
  if (!nhl::observer::TakeQuit()) return;
  REXLOG_INFO("[observer] leaving: this copy quits the match");
  // The session is left once the match report is answered. With more than two humans in the match sub_829A7328 makes
  // one only for a player whose own 0x40 bit is up, which marks the report as a quitter's: without it a spectator
  // stayed in the game, and the next Spectate was refused as busy (run lv1 2026-12-23). Blaze keeps none of theirs.
  const uint32_t online_game = REX_LOAD_U32(0x83B6DCFC);
  if (const uint32_t report = online_game ? REX_LOAD_U32(online_game + 20) : 0) REX_STORE_U8(report + 723, 1);
  PPCContext c = ctx;
  c.r3.u64 = state;
  sub_829EEA90(c, base);
}
