// The website's Watch button (documentation/online/spectating-design.md, contract C10): a signed-in player presses
// Watch on a live game, and this game, if it is open and online, joins that game as a
// spectator by the in-game path (contract C8, nhl::observer::RequestSpectate from C9).
//
// While online with an account (NHL_ONLINE, NHL_ACCOUNT_TOKEN and NHL_MATCH_SERVER, as
// online/client/profile/account.h), a worker thread long-polls the match server for a pending request
// (GET /api/spectate/pending?wait=25: held until a Watch comes or 25 s pass, so an open game
// costs ~2 requests a minute and gets a Watch at once; the poll also tells the server this
// game is open), hands one to RequestSpectate, and acks the outcome: joined, busy, not_online
// or failed. Failures back off from 5 s to 2 minutes. An observer copy started with
// NHL_OBSERVER=1 (the rig, the rink feed) never polls.
//
// HYPOTHESIS: RequestSpectate may be called from any thread (C9 says "Any thread" for its
// API) and returns at once; Started means the join began, which is acked as "joined".

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <thread>

#include <rex/logging.h>

#include "online/client/profile/account.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "online/client/network/online.h"

namespace {

constexpr int kHoldSeconds = 25;  // the server's SPECTATE_HOLD
constexpr int kBackoffMin = 5, kBackoffMax = 120;  // seconds, after a failed poll

const char* Result(nhl::observer::SpectateRequest r) {
  using R = nhl::observer::SpectateRequest;
  switch (r) {
    case R::Started: return "joined";
    case R::Busy: return "busy";
    case R::NotOnline: return "not_online";
    default: return "failed";
  }
}

// This copy only watches, and its player asked for another game: out of this one, as Stop Spectating, and back in the
// menus, which take the next join.
void StopWatching() {
  using namespace std::chrono_literals;
  REXLOG_INFO("[spectate-remote] leaving the match on the screen for another");
  const uint32_t shown = nhl::midjoin::MenusShown();
  nhl::observer::RequestLeave();
  for (int tries = 0; nhl::observer::On() && tries < 240; ++tries) std::this_thread::sleep_for(250ms);
  for (int tries = 0; nhl::midjoin::MenusShown() == shown && tries < 120; ++tries) std::this_thread::sleep_for(250ms);
  for (int tries = 0; !nhl::midjoin::MenusReady() && tries < 120; ++tries) std::this_thread::sleep_for(250ms);
}

void Run() {
  // Let the runtime and the log start first.
  std::this_thread::sleep_for(std::chrono::seconds(10));
  if (!nhl::online::Enabled() || !nhl::account::Available()) return;
  REXLOG_INFO("[spectate-remote] waiting for the website's Watch");
  int backoff = 0;
  uint64_t last = 0;  // the game last joined from here
  for (;;) {
    nhl::account::SpectateAsk ask;
    const auto asked = std::chrono::steady_clock::now();
    const int status = nhl::account::WaitSpectateRequest(kHoldSeconds, &ask);
    if (status == 204) {
      backoff = 0;
      // Held the whole time, nothing came: ask again at once. Answered early (a server over
      // its cap of held polls, or one that doesn't hold): wait first, never a tight loop.
      if (std::chrono::steady_clock::now() - asked < std::chrono::seconds(kBackoffMin))
        std::this_thread::sleep_for(std::chrono::seconds(kBackoffMin));
      continue;
    }
    if (status != 200) {  // no answer, signed out, an old server...: wait longer each time
      backoff = backoff ? std::min(backoff * 2, kBackoffMax) : kBackoffMin;
      std::this_thread::sleep_for(std::chrono::seconds(backoff));
      continue;
    }
    backoff = 0;
    // The launcher sends one as it starts the game. Asked for on the title screen, the join gave up after 60 s with
    // the player still there (run cs1), so it waits for the menus: three minutes, as long as the server keeps it.
    for (int tries = 0; !nhl::midjoin::MenusUp() && tries < 360; ++tries) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    // Pressed as this player's last match closed, the join was lost among the menus coming up: its game
    // was joined and never loaded (run cx1).
    for (int tries = 0; !nhl::midjoin::MenusReady() && tries < 60; ++tries) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    const bool watching = nhl::observer::On() && !nhl::midjoin::Playing();
    const bool same = watching && ask.game_id == last;  // on the screen already: a join only asks for its position
    if (watching && !same) StopWatching();
    if (ask.seat.empty() && !nhl::observer::On()) nhl::midjoin::WatchOnly();
    auto started = same ? nhl::observer::SpectateRequest::Started : nhl::observer::RequestSpectate(ask.game_id);
    // One the launcher sent as it started the game comes before the game signs in online:
    // tried again until it has (the menus take a minute or so).
    for (int tries = 0; started == nhl::observer::SpectateRequest::NotOnline && tries < 45; ++tries) {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      started = nhl::observer::RequestSpectate(ask.game_id);
    }
    // A join (the launcher's or the in-game list's): ask for its position once watching.
    if (started == nhl::observer::SpectateRequest::Started && !ask.seat.empty() && ask.seat != "lobby")
      nhl::midjoin::WantSeat(ask.seat);
    if (started == nhl::observer::SpectateRequest::Started) last = ask.game_id;
    const char* result = Result(started);
    REXLOG_INFO("[spectate-remote] watch game {} ({}): {}", ask.game_id, ask.mode, result);
    if (!nhl::account::AckSpectate(ask.id, result)) REXLOG_WARN("[spectate-remote] ack not delivered");
  }
}

[[maybe_unused]] const bool g_started = [] {
  // Only environment reads here: other files' statics may not be built yet.
  const char* online = std::getenv("NHL_ONLINE");
  const char* observer = std::getenv("NHL_OBSERVER");
  if (!online || *online != '1' || (observer && *observer == '1')) return false;
  std::thread(Run).detach();
  return true;
}();

}  // namespace
