// The AI skaters' decision agents, which no checkpoint holds.
//
// The game keeps a "RealAI" agent per computer skater and kind of decision (goalie, puck carrier, hitting,
// defence, stick work). One is made when the skater first needs it, kept for the whole match, and decides again
// each time its own countdown ends. A copy that starts late makes its own, so its skaters decided on other ticks
// than the players'. Mostly they decide the same; now and then one throws a hit on one copy only, and the copies
// are apart until the next faceoff (runs dz3, el1 2026-12-23, 220 and 265 records after the late start).
//
// So at each faceoff every copy makes the agents it has like new ones: a late copy, which has none yet, gets the
// same when its skaters first need them. The game's own reset leaves some fields (run ra1). Deleting them instead
// crashes: the game keeps pointers to them elsewhere (run rb1).
#include "online/client/spectating/ai_agents.h"

#include <cstring>

#include <rex/hook.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

REX_EXTERN(sub_835F46B0);  // an agent's inputs (r3 = agent + 256) to the defaults r4

namespace {

constexpr uint32_t kSkater = 1280;

// The agent's own reset, its vtable's third. `ctx` a copy: the macro calls with that name.
void Reset(PPCContext ctx, uint8_t* base, uint32_t agent) {
  ctx.r3.u64 = agent;
  REX_CALL_INDIRECT_FUNC(REX_LOAD_U32(REX_LOAD_U32(agent) + 8));
}

// What is in an agent once the game has made it (sub_835F5798, sub_835F35F0, then the manager's own sub_835728D0).
void Renew(PPCContext& ctx, uint8_t* base, uint32_t manager, uint32_t agent) {
  // Its first countdown is worked out before it has a skater: with one, his skill changes it (sub_835647C8).
  const uint32_t skater = REX_LOAD_U32(agent + kSkater);
  REX_STORE_U32(agent + kSkater, 0);
  Reset(ctx, base, agent);
  REX_STORE_U32(agent + kSkater, skater);

  for (uint32_t at : {1036u, 1040u, 1076u, 1152u, 1160u, 1168u, 1172u}) REX_STORE_U32(agent + at, 0);
  for (uint32_t at : {1156u, 1164u, 1176u, 1177u, 1178u}) REX_STORE_U8(agent + at, 0);
  // Its last two sets of inputs, each with its size 8 bytes before it (sub_8281BBB0).
  for (uint32_t at : {1024u, 1092u})
    if (const uint32_t inputs = REX_LOAD_U32(agent + at))
      std::memset(REX_RAW_ADDR(inputs), 0, REX_LOAD_U32(inputs - 8));
  PPCContext c = ctx;
  c.r3.u64 = agent + 256;
  c.r4.u64 = REX_LOAD_U32(REX_LOAD_U32(manager + 772) + 24);
  sub_835F46B0(c, base);
}

}  // namespace

namespace nhl::observer {

void RenewAiAgents(PPCContext& ctx, uint8_t* base) {
  // As the game walks them (sub_834F1630): *(game + 408) +8 their number, +12 the managers; a manager's agents
  // are the pointers from +516 to +520.
  const uint32_t game = REX_LOAD_U32(0x83C1E89C);
  const uint32_t kinds = game ? REX_LOAD_U32(game + 408) : 0;
  if (!kinds) return;
  for (uint32_t i = 0, n = REX_LOAD_U32(kinds + 8); i < n; ++i) {
    const uint32_t manager = REX_LOAD_U32(REX_LOAD_U32(kinds + 12) + 4 * i);
    if (!manager) continue;
    for (uint32_t at = REX_LOAD_U32(manager + 516), end = REX_LOAD_U32(manager + 520); at < end; at += 4)
      Renew(ctx, base, manager, REX_LOAD_U32(at));
  }
}

}  // namespace nhl::observer
