// A spectator's choice of an open position in an EASHL match in progress (documentation/online/mid-match-join.md,
// "The lobby screens"). The spectator's pause menu lists the positions Blaze says are open
// (RSOPEN, "H:LD,A:G"); picking one sends it on the relay stream (observer::SendSeatRequest),
// and Blaze claims it: it then shows in RSWAIT ("<position>=<gamertag>,...") until the faceoff
// where RSJOIN names the player, or it is refused and never shows there.

#include <array>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>

#include <rex/logging.h>

#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"

namespace nhl::midjoin {
namespace {

constexpr const char* kSeats[6] = {"G", "LD", "RD", "LW", "C", "RW"};  // MidMatch.cs Seat order
// A request Blaze has not listed in RSWAIT this long after it was sent was refused.
constexpr std::chrono::seconds kAnswerTime{6};
// How long the menu and the tag show a refusal.
constexpr std::chrono::seconds kRefusedShown{6};

std::mutex g_mutex;
std::array<bool, 12> g_open{};
bool g_full = false;  // RSOPEN "-": the match takes joins, nothing is open
int g_asked = -1;  // the position asked for (index), -1 none
bool g_waiting = false, g_joining = false, g_refused = false;
std::chrono::steady_clock::time_point g_asked_at, g_refused_at;

const std::string& Self() {
  static const std::string name = [] {
    const char* v = std::getenv("NHL_PROFILE_NAME");
    return std::string(v ? v : "");
  }();
  return name;
}

// "H:RW" -> 11; -1 for anything else.
int Index(std::string_view text) {
  if (text.size() < 3 || text[1] != ':' || (text[0] != 'H' && text[0] != 'A')) return -1;
  const std::string_view seat = text.substr(2);
  for (int i = 0; i < 6; ++i)
    if (seat == kSeats[i]) return (text[0] == 'A' ? 6 : 0) + i;
  return -1;
}

template <class F> void EachItem(std::string_view list, F f) {
  while (!list.empty()) {
    const size_t comma = list.find(',');
    f(list.substr(0, comma));
    if (comma == std::string_view::npos) break;
    list.remove_prefix(comma + 1);
  }
}

}  // namespace

namespace {
// The position a list join asked for was taken first (two joiners at once): the chooser opens by
// itself once more, for another (OfferChooser).
bool g_reoffer = false;  // under g_mutex
bool g_auto_offered = false;  // under g_mutex
// A join from the launcher or the in-game lobby list (WantSeat): the position picked there ("*":
// none picked). Kept across the role's start (ResetSeats), used once.
bool g_want = false;
bool g_from_list = false;  // this spectate came from a list join (until the next Watch)
std::string g_wanted;
}  // namespace

std::string SeatText(int index) {
  if (index < 0 || index >= 12) return {};
  return std::string(index < 6 ? "H:" : "A:") + kSeats[index % 6];
}

namespace {
int g_pick = -1;  // the position shown while choosing, -1 not choosing
// A team's positions top to bottom as the chooser lists them: C, RW, LW, RD, LD, G.
constexpr int kListed[6] = {4, 5, 3, 2, 1, 0};
int ListedAt(int seat) {
  for (int k = 0; k < 6; ++k)
    if (kListed[k] == seat) return k;
  return 0;
}
// Under g_mutex: the next open position on `from`'s team in list order (`from` itself when it is
// the only one).
int StepInTeam(int from, int dir) {
  const int team = from / 6, at = ListedAt(from % 6);
  for (int k = 1; k <= 6; ++k) {
    const int i = team * 6 + kListed[((at + dir * k) % 6 + 6) % 6];
    if (g_open[i]) return i;
  }
  return -1;
}
// Under g_mutex: where the chooser opens: the first open position in list order, home first.
int FirstListed() {
  for (int team : {0, 1})
    for (int seat : kListed)
      if (g_open[team * 6 + seat]) return team * 6 + seat;
  return -1;
}
// Under g_mutex: `team`'s position for `from`: the same position when it is open there, else that
// team's first open one in list order; `from` when that team has none.
int ToTeam(int from, int team) {
  if (from / 6 == team) return from;
  if (g_open[team * 6 + from % 6]) return team * 6 + from % 6;
  for (int seat : kListed)
    if (g_open[team * 6 + seat]) return team * 6 + seat;
  return from;
}
}  // namespace

void OnSeats(const std::string& rsopen, const std::string& rswait, const std::string& rsjoin) {
  std::array<bool, 12> open{};
  EachItem(rsopen, [&](std::string_view s) {
    if (const int i = Index(s); i >= 0) open[i] = true;
  });
  int waiting = -1;
  EachItem(rswait, [&](std::string_view s) {
    const size_t eq = s.find('=');
    if (eq != std::string_view::npos && s.substr(eq + 1) == Self()) waiting = Index(s.substr(0, eq));
  });
  // RSJOIN "<team>:<lineup entry>:<gamertag>": this player's join is under way.
  const size_t last = rsjoin.rfind(':');
  const bool joining = !Self().empty() && last != std::string::npos && rsjoin.substr(last + 1) == Self();

  bool offer = false;
  {
  std::lock_guard lock(g_mutex);
  if (open != g_open || (rsopen == "-") != g_full)
    REXLOG_INFO("[seat] open positions now '{}'", rsopen);  // rigs and reports read the chooser's offer by it
  g_open = open;
  g_full = rsopen == "-";
  if (g_pick >= 0 && !g_open[g_pick]) {
    // Taken while it was highlighted: on to that team's next open position, else the other team's.
    const int was = g_pick, next = StepInTeam(g_pick, 1);
    g_pick = next >= 0 ? next : FirstListed();
    REXLOG_INFO("[seat] {} was taken; choosing {}", SeatText(was), g_pick >= 0 ? SeatText(g_pick) : "nothing: none open");
  }
  if (waiting >= 0 && (!g_waiting || waiting != g_asked))
    REXLOG_INFO("[seat] Blaze holds {} for this player until the next faceoff", SeatText(waiting));
  if (joining && !g_joining) REXLOG_INFO("[seat] joining now ({})", rsjoin);
  // RSJOIN moved on from this player: the join is done (or the relay gave it up, and Blaze
  // cancelled the claim). Either way the request is over, not refused.
  if (g_joining && !joining) g_asked = -1;
  g_joining = joining;
  g_waiting = waiting >= 0;
  if (g_waiting) g_asked = waiting;
  const auto now = std::chrono::steady_clock::now();
  if (g_asked >= 0 && !g_waiting && !g_joining && now - g_asked_at > kAnswerTime) {
    REXLOG_INFO("[seat] {} refused or no longer held", SeatText(g_asked));
    g_asked = -1;
    g_reoffer = true;
    g_refused = true;
    g_refused_at = now;
  }
  if (g_refused && now - g_refused_at > kRefusedShown) g_refused = false;
  offer = nhl::observer::On() && !Playing() && (!nhl::observer::FromWebsiteWatch() || g_want || g_from_list);
  }
  if (offer) OfferChooser();
}

bool AskSeat(int index) {
  const std::string text = SeatText(index);
  if (index >= 0 && text.empty()) return false;
  if (!nhl::observer::SendSeatRequest(text)) {
    REXLOG_WARN("[seat] {} not sent: no relay stream", index >= 0 ? text : "withdrawal");
    return false;
  }
  REXLOG_INFO("[seat] asked for {}", index >= 0 ? text : "nothing (withdrawn)");
  std::lock_guard lock(g_mutex);
  g_asked = index;
  g_asked_at = std::chrono::steady_clock::now();
  g_refused = false;
  if (index < 0) g_waiting = false;
  return true;
}

// The spectator's pad (online/client/spectating/observer_camera.cpp): BACK starts choosing among
// the open positions (or withdraws a request under way), LEFT picks the away team and RIGHT the
// home team (the chooser shows away on the left), UP/DOWN go through that team's open positions,
// A asks, B stops.
void PickButton(PickInput input) {
  int ask = -2;  // -2 nothing to send
  {
    std::lock_guard lock(g_mutex);
    const bool busy = g_joining || g_waiting || g_asked >= 0;
    const int before = g_pick;
    switch (input) {
      case PickInput::kBack:
        if (g_joining) break;               // the hand-over is under way
        if (busy) { ask = -1; break; }      // withdraw
        g_pick = g_pick >= 0 ? -1 : FirstListed();
        break;
      case PickInput::kLeft:
      case PickInput::kRight:
        if (g_pick >= 0) g_pick = ToTeam(g_pick, input == PickInput::kLeft ? 1 : 0);
        break;
      case PickInput::kUp:
      case PickInput::kDown:
        if (g_pick >= 0) {
          const int next = StepInTeam(g_pick, input == PickInput::kDown ? 1 : -1);
          if (next >= 0) g_pick = next;
        }
        break;
      case PickInput::kConfirm:
        if (g_pick >= 0) ask = g_pick, g_pick = -1;
        break;
      case PickInput::kCancel:
        g_pick = -1;
        break;
    }
    if (g_pick >= 0 && g_pick != before) REXLOG_INFO("[seat] choosing {}", SeatText(g_pick));  // rigs steer by it
  }
  if (ask != -2 && !AskSeat(ask) && ask >= 0) {
    std::lock_guard lock(g_mutex);  // no stream yet: still choosing
    g_pick = ask;
  }
}

// A spectator who came from the game browser's Join Mid-Game: the chooser opens by itself, once a
// match, as soon as Blaze lists an open position (also while the copy still loads or catches up: the relay
// places a claim only once its game plays live). A website Watch only watches: BACK opens it.
void WantSeat(const std::string& seat) {
  std::lock_guard lock(g_mutex);
  g_want = g_from_list = true;
  g_wanted = seat;
  g_auto_offered = false;
  REXLOG_INFO("[seat] joining from the lobby list: {}", seat == "*" ? std::string("any position") : seat);
}

bool WantsSeat() {
  std::lock_guard lock(g_mutex);
  return g_want || g_from_list;
}

void WatchOnly() {
  std::lock_guard lock(g_mutex);
  g_want = g_from_list = false;
}

void OfferChooser() {
  int ask = -1;
  {
    std::lock_guard lock(g_mutex);
    if (g_reoffer && g_auto_offered && g_pick < 0 && g_asked < 0 && !g_waiting && !g_joining) {
      g_auto_offered = g_reoffer = false;
      REXLOG_INFO("[seat] the position asked for went to someone else: choosing another");
    }
    if (g_auto_offered || g_pick >= 0 || g_asked >= 0 || g_waiting || g_joining) return;
    const int wanted = g_want ? Index(g_wanted) : -1;
    if (wanted >= 0 && g_open[wanted]) {
      ask = wanted;
    } else {
      const int first = FirstListed();
      if (first < 0) return;
      g_pick = first;
      REXLOG_INFO("[seat] joined from {}: choosing a position", g_want ? "the lobby list" : "the game browser");
      REXLOG_INFO("[seat] choosing {}", SeatText(first));
    }
    g_auto_offered = true;
    g_want = false;
  }
  if (ask >= 0 && !AskSeat(ask)) {  // no stream yet: again with the next news from Blaze
    std::lock_guard lock(g_mutex);
    g_want = true;
    g_auto_offered = false;
  }
}

SeatView Seats() {
  std::lock_guard lock(g_mutex);
  SeatView v;
  v.pick = g_pick;
  v.open = g_open;
  v.asked = g_asked;
  v.full = g_full;
  v.state = g_joining ? SeatView::kJoining
            : g_waiting ? SeatView::kHeld
            : g_asked >= 0 ? SeatView::kAsked
            : g_refused ? SeatView::kRefused
                        : SeatView::kNone;
  return v;
}

void ResetSeats() {
  std::lock_guard lock(g_mutex);
  g_open = {};
  g_full = false;
  g_asked = g_pick = -1;
  g_waiting = g_joining = g_refused = false;
  g_auto_offered = g_reoffer = false;
}

}  // namespace nhl::midjoin
