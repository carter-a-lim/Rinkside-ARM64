// Versus/HUT and team matches on the relay: own inputs sent in step with the relay's tick (on by default,
// NHL_VERSUS_PHASE=0 off; documentation/online/client-online.md).
//
// The relay uses one input per player on each 33.33 ms tick. The game sends one every 34 ms, so
// an input reached the relay anywhere from 0 to 33 ms before the tick that used it (17 ms on
// average, all of it delay), sliding by 0.67 ms each time until one missed its tick: every 1.7 s
// the relay repeated the previous input (2% of rounds in every 2-player game).
//
// Here sends follow the relay's 33.33 ms, and their phase settles just ahead of the tick:
// - searching: sends slide later by 0.67 ms a round, as the 34 ms clock did, until one misses.
//   Inputs queued at the relay during loading drain on the way.
// - held: a miss moves the phase kStep earlier; without misses it slides back later by kStep
//   every kDecayMs. So the wait is only as long as this player's own jitter needs. At kMaxLead
//   and still missing often: the path changed, search again (rare misses there are lost packets,
//   which no lead covers).
// - backlog: an input that came late leaves one more in the relay's queue, and at the relay's
//   own rate that never drains: every later input would be a whole tick (33 ms) older. When the
//   time from send to use stays a tick above the best seen, that many sends are left out. If the
//   time does not come down, the round trip itself grew: that becomes the new reference, and the
//   edge is searched for again.
// - above the floor: the relay stops its tick at faceoffs and starts it again at another phase,
//   which can leave every input waiting longer without a miss. When the time from edge to use
//   stays kAboveFloor over the match's best, search again (after kRetryMs, then ever more
//   rarely while it does not help: the path itself got longer).
//
// Times are kept relative to the edge: the latest moment an input can be sent and still make its
// tick, by the best estimate so far (the scheduled send + the lead). The schedule, not the real
// send, is what counts, so a PC whose passes delay its sends misses, and gets an earlier phase,
// like one on a jittery link.
//
// Only when this copy samples and sends its own input changes. What every copy simulates is
// still decided by the relay, so copies with and without this play together.

#include "online/client/netplay/versus_phase.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include <rex/logging.h>

namespace nhl::versus_phase {
namespace {

constexpr double kPeriod = 1000.0 / 30.0;  // the relay's tick
constexpr double kSearchSlide = 0.67;      // ms later per round while searching
constexpr double kStep = 4.0;              // ms earlier per miss
constexpr double kDecayMs = 20000.0;       // time to give kStep back
constexpr double kFirstLead = 5.0;         // ahead of the edge the search found
constexpr double kMaxLead = 17.0;
constexpr double kOftenMs = 4000.0;        // kOften misses at kMaxLead within this: search again
constexpr int kOften = 4;
constexpr double kTooLate = 20.0;          // a send this late leaves its slot out instead
constexpr double kBacklog = 22.0;          // above the reference: a tick, less some jitter
constexpr double kAboveFloor = 6.0;
constexpr double kRetryMs = 10000.0;
constexpr double kNoReference = 1e9;
constexpr int kWindow = 4;                 // rounds the backlog test looks at
constexpr int kFloorWindows = 8;           // windows the floor test looks at (1 s)

struct State {
  bool started = false, searching = true, team = false;
  double due = 0, lead = 0;
  double edge[64] = {};      // by own-send ring entry
  double last_shift = -1e9;  // misses close together are one event
  double reference = kNoReference;  // best edge-to-use time
  double window_best = kNoReference;
  int window_n = 0;
  double skip_edge = -1e9;   // inputs scheduled before this were sent before the last skip
  double before_skip = 0;    // window_best that led to it; 0: no skip to judge
  double floor = kNoReference;  // the match's best edge-to-use time
  double roll_best = kNoReference;
  int roll_n = 0;
  double search_at = 0, search_wait = kRetryMs;
  int capped = 0;            // misses at kMaxLead since `capped_at`
  double capped_at = -1e9;
  // Log, per report
  uint32_t rounds = 0, misses = 0, skips = 0, searches = 0;
  double age_sum = 0;
  uint32_t age_n = 0;
};
State g;  // the sim thread only

void Search() {
  g.searching = true;
  g.lead = 0;
  g.capped = 0;
  ++g.searches;
}

void Miss(double now) {
  ++g.misses;
  if (now - g.last_shift < 500) return;
  g.last_shift = now;
  if (g.searching) {
    g.searching = false;
    g.lead = kFirstLead;
    g.due -= kFirstLead;
  } else if (g.lead + kStep <= kMaxLead) {
    g.lead += kStep;
    g.due -= kStep;
  } else {
    if (now - g.capped_at > kOftenMs) {
      g.capped_at = now;
      g.capped = 0;
    }
    if (++g.capped >= kOften) Search();
  }
}

void Used(double edge, double now) {
  const double age = now - edge;
  g.age_sum += age + g.lead;
  ++g.age_n;
  if (edge < g.skip_edge) return;  // sent before the last skip: says nothing about it
  g.window_best = g.window_n ? std::min(g.window_best, age) : age;
  if (++g.window_n < kWindow) return;
  g.window_n = 0;
  const double best = g.window_best;
  if (g.before_skip > 0) {
    const bool came_down = best < g.before_skip - 0.6 * kPeriod;
    g.before_skip = 0;
    if (!came_down) {
      g.reference = best;
      Search();
    }
  }
  g.reference = std::min(g.reference, best);
  g.floor = std::min(g.floor, best);
  g.roll_best = g.roll_n ? std::min(g.roll_best, best) : best;
  if (++g.roll_n >= kFloorWindows) {
    g.roll_n = 0;
    if (g.roll_best <= g.floor + kAboveFloor) {
      g.search_wait = kRetryMs;
    } else if (!g.searching && now >= g.search_at) {
      Search();
      g.search_at = now + g.search_wait;
      g.search_wait = std::min(g.search_wait * 2, 160000.0);
    }
  }
  if (best <= g.reference + kBacklog) return;
  const int extra = std::clamp(int(std::lround((best - g.reference) / kPeriod)), 1, 4);
  g.before_skip = best;
  g.due += kPeriod * extra;
  g.skip_edge = g.due + g.lead - 1;
  g.skips += extra;
}

}  // namespace

bool On() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_VERSUS_PHASE");
    return !(v && v[0] == '0');
  }();
  return on;
}

bool Active() { return On() && g.started; }

bool Team() { return g.started && g.team; }

double NowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Reset() { g = State{}; }

double DueInMs() {
  const double now = NowMs();
  // Slots a stall ran past are left out; the relay repeated the last input for them already.
  if (now - g.due > kTooLate) g.due += kPeriod * std::ceil((now - g.due - kTooLate) / kPeriod);
  return g.due - now;
}

void OnSend(uint32_t entry, bool paced) {
  if (!paced || !g.started) {
    g.started = true;
    g.due = NowMs();
  }
  g.edge[entry & 63] = g.due + g.lead;
  g.due += kPeriod;
}

void OnTeamSend(uint32_t entry, bool paced) {
  g.team = true;
  OnSend(entry, paced);
}

void OnRound(uint32_t consumed, int entry) {
  const double now = NowMs();
  ++g.rounds;
  if (consumed) {
    Used(g.edge[entry & 63], now);
    if (g.searching) {
      g.due += kSearchSlide;
    } else {
      // Faster the longer nothing misses: a path that got shorter is found in a minute.
      const double back = kStep * kPeriod / kDecayMs * (1 + std::floor((now - g.last_shift) / kDecayMs));
      g.due += back;
      g.lead = std::max(0.0, g.lead - back);  // at 0 the edge itself moves later
    }
  } else if (entry >= 0 && now - g.edge[entry & 63] > g.reference - kPeriod / 2) {
    // Our oldest input under way was meant for this round. (Not a miss: a round after a slot we
    // left out, or one of the relay's catch-up for the other player.)
    Miss(now);
  }
  if (g.rounds % 900 == 0) {
    REXLOG_INFO("[versus-phase] {}{}{} rounds: input used {:.1f} ms after its send (best {:.1f}), {} missed ticks, "
                "{} sends left out, lead {:.1f} ms{}, searches {}",
                On() ? "" : "off: ", g.team ? "team, " : "", g.rounds, g.age_n ? g.age_sum / g.age_n : 0.0, g.reference, g.misses, g.skips, g.lead,
                g.searching ? " (searching)" : "", g.searches);
    g.age_sum = 0;
    g.age_n = 0;
    g.misses = g.skips = 0;
  }
}

}  // namespace nhl::versus_phase
