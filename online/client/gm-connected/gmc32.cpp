// GM Connected with 32 teams: the mode switch (online/client/gm-connected/gmc32.h, documentation/online/gmc-32-teams.md).
//
// The game's league code is shared by offline Season / Be a GM / Be a Pro and GM Connected. The
// changed functions (gmc32_patched.gen.cpp) always give their objects room for 32 NHL teams; what
// they count (30 or 32 NHL teams, 60 or 64 league teams) follows nhl_gmc32:
// - on when the front end opens GM Connected (its "series", nhl_gmc32_series) and when the game
//   talks to the league service (online/client/gm-connected/league_transport.cpp);
// - off when the front end opens another mode, and when an offline league is set up (its NHL and
//   farm lists are written in code, sub_82B28FB0 / sub_82B3DFC8, which GM Connected never runs).
// NHL_GMC32=1 / 0 forces it (dev).

#include "online/client/gm-connected/gmc32.h"
#ifndef NHL_OFFLINE_ONLY
#include "online/client/network/online.h"
#endif

#include <cstdlib>
#include "offline/franchise/live_start.h"
#include "offline/franchise/career_roster.h"
#include <mutex>
#include <string>
#include <unordered_set>

#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

extern "C" int nhl_gmc32 = 0;
extern "C" int nhl_gmc32_offline = 0;

namespace {
constexpr uint32_t kGmcSeries = 5;  // sub_82A731E0's kind for GM Connected
bool g_roster32 = false;            // nhl_gmc32_roster
// The roster rooms (sub_82A07E58 reads (table, rows) pairs): nhlfutureschedule (97), nhlschedule (98).
constexpr uint32_t kFutureSchedule = 97, kSchedule = 98;
constexpr uint32_t kRoom32 = 1345;  // 32 x 84 / 2 games and a spare row
}  // namespace

namespace {
int Forced() {
  static const int forced = [] {
    const char* v = std::getenv("NHL_GMC32");
    return v && *v ? (*v == '0' ? 0 : 1) : -1;
  }();
  return forced;
}
}  // namespace

extern "C" void nhl_gmc32_enter() {
  if (Forced() >= 0) {
    nhl_gmc32 = Forced();
    return;
  }
  if (!nhl_gmc32) REXLOG_INFO("[gmc32] 32 NHL teams ({})", nhl_gmc32_offline ? "an offline league" : "GM Connected");
  nhl_gmc32 = 1;
}

extern "C" void nhl_gmc32_leave() {
  if (Forced() >= 0) {
    nhl_gmc32 = Forced();
    return;
  }
  if (nhl_gmc32) REXLOG_INFO("[gmc32] 30 NHL teams");
  nhl_gmc32 = 0;
}

extern "C" void nhl_gmc32_probe(uint32_t function) {
  static const bool on = [] {
    const char* v = std::getenv("NHL_GMC32_PROBE");
    return v && *v && *v != '0';
  }();
  if (!on) return;
  static std::mutex m;
  static std::unordered_set<uint32_t> seen;
  std::lock_guard lock(m);
  if (seen.insert(function).second)
    REXLOG_INFO("[gmc32] probe: sub_{:08X} first called (mode {})", function, nhl_gmc32);
}

extern "C" void nhl_gmc32_note(uint32_t what, uint32_t a, uint32_t b) {
  static const bool on = [] {
    const char* v = std::getenv("NHL_GMC32_PROBE");
    return v && *v && *v != '0';
  }();
  if (on) REXLOG_INFO("[gmc32] note {:08X}: {:08X} {:08X} (mode {})", what, a, b, nhl_gmc32);
}

// sub_82A731E0(r3 = kind): the front end makes its "series" (the teams and competitions its menus list,
// *0x83BD9784) when a mode opens; GM Connected's is kind 5. Its NHL competition is written in code
// (sub_82A1E910), so the mode has to be set before it is made.
extern "C" void nhl_gmc32_series(uint32_t kind) {
  REXLOG_INFO("[gmc32] series kind {} (roster of 32: {})", kind, g_roster32);
  if (kind == kGmcSeries) {
    nhl_gmc32_offline = 0;
    nhl_gmc32_enter();
#ifndef NHL_OFFLINE_ONLY
    nhl::online::GmcOpened();
    nhl::online::GmcIceOpen(true);
#endif
  } else if (g_roster32) {
    nhl_gmc32_offline = 1;
    nhl_gmc32_enter();
  } else {
    nhl_gmc32_offline = 0;
    nhl_gmc32_leave();
  }
}

// sub_82B28FB0(r3 = a League: one competition, its teams' roster slots at +16: a count, then the slots) gives
// each of the league's teams the next free team key.
extern "C" void nhl_gmc32_setup(uint8_t* base, uint32_t function, uint32_t lr, uint32_t league) {
  const uint32_t count = league ? REX_LOAD_U32(league + 16) : 0;
  std::string slots;
  for (uint32_t i = 0; i < count && i < 8; ++i) slots += " " + std::to_string(REX_LOAD_U32(league + 20 + 4 * i));
  REXLOG_INFO("[gmc32] league set-up sub_{:08X} from {:08X} (mode {}, offline {}): {} teams,{}{}", function, lr,
              nhl_gmc32, nhl_gmc32_offline, count, slots, count > 8 ? " ..." : "");
}

extern "C" int nhl_gmc32_roster_ready() { return g_roster32; }

extern "C" void nhl_gmc32_roster(bool ready) {
  g_roster32 = ready;
  if (ready) REXLOG_INFO("[gmc32] the roster has 32 NHL teams: offline leagues get them");
}

extern "C" uint32_t nhl_gmc32_room(uint32_t table, uint32_t rows) {
  return g_roster32 && (table == kFutureSchedule || table == kSchedule) ? kRoom32 : rows;
}

// sub_82B1B9D8(r3 = a League): a saved league is loaded. Its teams are rebuilt from its own states (20: how
// many, 21: the first key) into the team list at +16 (a count, then the keys). The NHL's (first key 0) says
// how many NHL teams the league was made with: one saved before the 32-team roster has 30, and the 32-team
// counts would read teams it does not have, so it keeps playing with 30 (documentation/game/bagm-32-teams.md).
REX_EXTERN(__imp__sub_82B1B9D8);
extern "C" REX_FUNC(sub_82B1B9D8) {
  const uint32_t league = ctx.r3.u32;
  nhl::career::BeforeLeagueLoad(ctx, base);
  nhl::live::BeforeLeagueLoad(ctx, base);
  __imp__sub_82B1B9D8(ctx, base);
  if (nhl_gmc32 && !nhl_gmc32_offline) return;  // GM Connected: the service's teams
  const uint32_t count = REX_LOAD_U32(league + 16), first = count ? REX_LOAD_U32(league + 20) : 1;
  if (first != 0 || (count != 30 && count != 32)) return;  // not the NHL
  REXLOG_INFO("[gmc32] a saved league with {} NHL teams is loaded", count);
  if (count == 30) {
    nhl_gmc32_offline = 0;
    nhl_gmc32_leave();
  } else if (g_roster32) {
    nhl_gmc32_offline = 1;
    nhl_gmc32_enter();
    nhl_bagm32_prospects_loaded(ctx, base);  // a career made before its Top Prospects teams were (bagm32.cpp)
  }
}
