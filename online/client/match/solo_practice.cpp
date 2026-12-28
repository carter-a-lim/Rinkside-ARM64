// EASHL practice with one player: the match gets its link to the relay.
//
// Setup makes the match's comm in sub_83140A60(router, game): it walks the game's players for one who is not
// this copy's own and takes the link from that player's connection. Alone it finds nobody and returns 0, setup
// goes to state 9 (sub_832146C0), and the match loads without a comm: the relay never hears Ready, sends no
// rounds, and the game leaves some 4 s after the faceoff with "You have lost your connection to the other
// player(s)" (rig runs solo4 and solo5, 2026-12-26).
// On the relay every player's connection is the one link to it, so in a club practice (ClubIDPractice) that
// found nobody else, the walk runs again with the own player taken for another. Any other match keeps the
// failure: a lobby whose other players left must not start with one.

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"

REX_EXTERN(__imp__sub_83140A60);
REX_EXTERN(__imp__sub_82E63798);

namespace {
thread_local bool t_accept_own = false;  // inside the second walk
}

// Whether two player names are the same.
extern "C" REX_FUNC(sub_82E63798) {
  if (t_accept_own) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_82E63798(ctx, base);
}

extern "C" REX_FUNC(sub_83140A60) {
  const uint32_t router = ctx.r3.u32, game = ctx.r4.u32;
  __imp__sub_83140A60(ctx, base);
  if ((ctx.r3.u32 & 0xFF) || !nhl::online::ClubPractice()) return;
  ctx.r3.u64 = router;
  ctx.r4.u64 = game;
  t_accept_own = true;
  __imp__sub_83140A60(ctx, base);
  t_accept_own = false;
  const uint32_t comm = REX_LOAD_U32(router);
  REXLOG_INFO("[solo-practice] nobody else in the practice: comm {:08X}, link {:08X}", comm, comm ? REX_LOAD_U32(comm + 0xC) : 0);
}
