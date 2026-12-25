// What the skaters remember of the match's events, which no checkpoint holds either.
//
// The game keeps every event of the match (hits, shots, whistles) in one list. A skater's decisions ask it for a
// recent one ("did I hit him in the last second?", sub_8358F0D8), and the time asked for runs back from the
// newest event, so it can reach over a faceoff to a hit of the play before. A copy that started at that faceoff
// has no such event: its skater hit the same man again, and the copies were apart until the next faceoff (run rc2
// 2026-12-23, 248 records after the late start).
//
// So for the skaters no copy counts an event from before the last faceoff. Everything else (statistics, commentary,
// the rules) goes on seeing the whole list.
#include "online/client/spectating/ai_agents.h"

#include <rex/hook.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

namespace {

// The list's newest event at +8; an event's +8 the one before it. The game also takes old ones out again, so
// neither their number nor one of them tells where the last faceoff was: each older one is marked, in the three
// spare bytes behind its flag at +32.
constexpr uint32_t kGame = 0x83C1E89C, kEvents = 360, kNewest = 8, kOlder = 8, kFlag = 32;
constexpr uint32_t kMark = 0x52464F;

bool Forgotten(uint8_t* base, uint32_t event) { return (REX_LOAD_U32(event + kFlag) & 0xFFFFFF) == kMark; }

// A caller in the skaters' code (their states, decisions and movement).
bool Skaters(uint64_t lr) {
  const uint32_t from = uint32_t(lr);
  return (from >= 0x834E9000 && from < 0x835F0000) || (from >= 0x833BD030 && from < 0x833BD118);
}

// The two searches, newest event first (r3 the list, `start` the event to begin at or 0). `ticks` is how far back,
// and on return how long ago the event was, 0 with none; an empty list leaves it.
template <typename Search>
void Remember(PPCContext& ctx, uint8_t* base, uint32_t start, uint32_t ticks, Search search) {
  if (!Skaters(ctx.lr)) return search();
  const uint32_t newest = REX_LOAD_U32(ctx.r3.u32 + kNewest);
  if (!start && newest && Forgotten(base, newest)) {
    ctx.r3.u64 = 0;
    return;
  }
  search();
  if (!ctx.r3.u32 || !Forgotten(base, ctx.r3.u32)) return;
  ctx.r3.u64 = 0;
  REX_STORE_U32(ticks, 0);
}

}  // namespace

namespace nhl::observer {

void ForgetEvents(uint8_t* base) {
  const uint32_t game = REX_LOAD_U32(kGame);
  const uint32_t list = game ? REX_LOAD_U32(game + kEvents) : 0;
  for (uint32_t event = list ? REX_LOAD_U32(list + kNewest) : 0; event; event = REX_LOAD_U32(event + kOlder))
    REX_STORE_U32(event + kFlag, (REX_LOAD_U32(event + kFlag) & 0xFF000000) | kMark);
}

}  // namespace nhl::observer

// One type of event (r4), within *r5 ticks, r8 the start.
extern "C" REX_FUNC(sub_833BC660) {
  Remember(ctx, base, ctx.r8.u32, ctx.r5.u32, [&] { __imp__sub_833BC660(ctx, base); });
}

// Any of r5 types (r4), within *r6 ticks, r9 the start.
extern "C" REX_FUNC(sub_833BC888) {
  Remember(ctx, base, ctx.r9.u32, ctx.r6.u32, [&] { __imp__sub_833BC888(ctx, base); });
}
