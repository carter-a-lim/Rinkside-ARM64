// Mid-match join: a player leaves (the stock drop handler sub_831423E0). It gives the skater the
// leaver held his roster ratings back (sub_83325438: speed, shooting, ... at object +0x4D8) and
// finds him by a lookup of the leaver's user record (team, lineup slot) in the setup at
// 0x83C172E0. That table is each copy's own and a join does not reach it:
//  - a joiner's own record there still says team 0, slot 0, so when the home centre left, his
//    copy gave its skater 0 other ratings and left the centre's as they were: out of step a few
//    ticks into the next play (run w4 2026-12-21);
//  - a joiner who leaves has no record on any copy, so every copy read guest address 0 as one and
//    gave the team's skater 0 the ratings of a created player who does not exist.
// The lineup is the same on every copy, so once anyone has joined, and on every spectator's copy,
// the lookup answers from it while a player is being dropped.
#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/network/online.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_8313DFB8);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C;  // u32: gd (+0x68 / +0x6C the lineups)
constexpr uint32_t kEntry = 48, kHeld = 0x28;
constexpr uint32_t kUserOwner = 100, kUserHeld = 108;
bool g_dropping = false;  // sim thread
std::atomic<int64_t> g_opponents_left{0};  // steady clock, seconds; 0: never

int64_t Seconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

namespace nhl::midjoin {

void Dropping(bool on) { g_dropping = on; }

bool OpponentsLeft() {
  const int64_t at = g_opponents_left.load();
  return at && Seconds() - at < 60;
}

}  // namespace nhl::midjoin

// The user record of (r4 team, r5 lineup slot), 0 when there is none.
extern "C" REX_FUNC(sub_8313DFB8) {
  const uint32_t team = ctx.r4.u32, slot = ctx.r5.u32, gd = REX_LOAD_U32(kGameData);
  if (nhl::midjoin::Scouting()) {
    ctx.r3.u64 = nhl::midjoin::ScoutedUser(base, slot);
    return;
  }
  __imp__sub_8313DFB8(ctx, base);
  if (!g_dropping || !gd || team > 1 || slot > 5) return;
  const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team);
  if (!lineup) return;
  const uint32_t held = REX_LOAD_U32(lineup + kEntry * slot + kHeld), user = ctx.r3.u32;
  const bool own_table = !nhl::observer::On() && !nhl::midjoin::AnyJoined();
  REXLOG_INFO("[midjoin] leaver at team {} entry {}: holds {}, user record {:08X} (owner {}, holds {}){}", team, slot,
              int32_t(held), user, user ? int32_t(REX_LOAD_U32(user + kUserOwner)) : 0,
              user ? int32_t(REX_LOAD_U32(user + kUserHeld)) : 0, own_table ? "" : ": the lineup's");
  if (own_table) return;
  // The handler reads the two words straight after the call: a record below its stack frame does.
  const uint32_t record = (ctx.r1.u32 - 0x400) & ~0xFu;
  REX_STORE_U32(record + kUserOwner, 1);  // 0 is this copy's own user
  REX_STORE_U32(record + kUserHeld, held);
  ctx.r3.u64 = record;
}

// Whether the match goes on with these humans left (r4 home, r5 away): 0 ends it, as when a side has
// none. A joiner's copy drops the players who left before its checkpoint while it still has none of the
// earlier joiners in its lineup, so it saw their side empty and left the match at once (run a4
// 2026-12-21). Players only send a checkpoint from a match that goes on.
REX_EXTERN(__imp__sub_8313ABE8);
extern "C" REX_FUNC(sub_8313ABE8) {
  const uint32_t home = ctx.r4.u32, away = ctx.r5.u32;
  __imp__sub_8313ABE8(ctx, base);
  if (ctx.r3.u32 & 0xFF) return;
  if (!nhl::observer::On() || nhl::observer::JoinSettled() || nhl::observer::LeaveRequested()) {
    // The box that follows says "You have lost your connection to the other player(s)": this copy's player learns that
    // the others are gone instead, if it plays and it is the other side that is empty.
    const bool playing = !nhl::observer::On() || nhl::midjoin::Playing();
    int own = -1;
    if (const uint32_t gd = REX_LOAD_U32(kGameData))
      for (uint32_t team = 0; team < 2; ++team)
        for (uint32_t e = 0, l = REX_LOAD_U32(gd + 0x68 + 4 * team); l && e < 6; ++e)
          if (REX_LOAD_U32(l + kEntry * e) == 0) own = int(team);
    REXLOG_INFO("[midjoin] {} home and {} away humans left: the match ends (this copy's side {})", home, away, own);
    if (playing && own >= 0 && nhl::online::TeamPlayGame() && !nhl::observer::LeaveRequested() && (own ? away : home) && !(own ? home : away))
      g_opponents_left = Seconds();
    return;
  }
  REXLOG_INFO("[midjoin] {} home and {} away humans before the checkpoint: the match goes on", home, away);
  ctx.r3.u64 = 1;
}
