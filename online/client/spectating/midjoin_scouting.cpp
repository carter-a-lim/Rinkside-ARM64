// Club scouting (the pause menu's list of both teams' players) once somebody joined.
//
// sub_82A83E48 lists a team's users from the setup's table (0x83C172E0 + 12) by lineup slot and by position. That table
// is each copy's own, from before the match: a joiner's has nobody who plays, so the list said there were no skaters
// or goalies to display, and the players' copies never listed the joiner. While the list is made those two lookups
// answer from the lineup, which is the same on every copy. The table itself stays as it is: the sim reads it too.

#include <cstdint>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_82A83E48);
REX_EXTERN(__imp__sub_8313E000);

namespace {

constexpr uint32_t kUsers = 0x83C172EC + 4;  // u32[12]
constexpr uint32_t kRecord = 208, kNameSize = 16;
constexpr uint32_t kPosition = 100, kClub = 124, kClubAsset = 180, kCompleted = 196;

thread_local uint32_t t_users = 0;  // while the list is made: six records by lineup slot, one without a user zeroed
uint32_t g_users = 0;               // guest memory for them

bool Has(uint8_t* base, uint32_t user) { return REX_LOAD_U8(user + kCompleted) != 0; }

}  // namespace

uint32_t nhl::midjoin::ScoutedUser(uint8_t* base, uint32_t slot) {
  const uint32_t user = t_users && slot < 6 ? t_users + kRecord * slot : 0;
  return user && Has(base, user) ? user : 0;
}
bool nhl::midjoin::Scouting() { return t_users != 0; }

// r4 the team, r5 which players, r6 with this copy's own, r7 the list.
extern "C" REX_FUNC(sub_82A83E48) {
  const uint32_t team = ctx.r4.u32;
  if (team > 1 || (!nhl::observer::On() && !nhl::midjoin::AnyJoined())) return __imp__sub_82A83E48(ctx, base);
  if (!g_users) g_users = REX_KERNEL_MEMORY()->SystemHeapAlloc(6 * kRecord);
  if (!g_users) return __imp__sub_82A83E48(ctx, base);
  std::memset(REX_RAW_ADDR(g_users), 0, 6 * kRecord);
  int n = 0;
  for (uint32_t slot = 0; slot < 6; ++slot) {
    const uint32_t user = g_users + kRecord * slot;
    if (!nhl::midjoin::LineupUser(base, user, team, slot)) continue;
    // No club known, as a new record has it (sub_8313A9A0); somebody of the match's start keeps theirs.
    REX_STORE_U32(user + kClub, 0xFFFFFFFF);
    REX_STORE_U32(user + kClubAsset, 0xFFFFFFFF);
    for (uint32_t i = 0; i < 12; ++i) {
      const uint32_t had = REX_LOAD_U32(kUsers + 4 * i);
      if (!had || std::strncmp(reinterpret_cast<const char*>(REX_RAW_ADDR(had)), reinterpret_cast<const char*>(REX_RAW_ADDR(user)), kNameSize)) continue;
      std::memcpy(REX_RAW_ADDR(user + kClub), REX_RAW_ADDR(had + kClub), kCompleted - kClub);
    }
    REX_STORE_U8(user + kCompleted, 1);
    ++n;
  }
  REXLOG_INFO("[midjoin] club scouting: {} humans on team {}", n, team);
  t_users = g_users;
  __imp__sub_82A83E48(ctx, base);
  t_users = 0;
}

// The user record of (r4 team, r5 position), 0 when there is none.
extern "C" REX_FUNC(sub_8313E000) {
  if (!nhl::midjoin::Scouting()) return __imp__sub_8313E000(ctx, base);
  const uint32_t position = ctx.r5.u32;
  ctx.r3.u64 = 0;
  for (uint32_t slot = 0; slot < 6; ++slot)
    if (const uint32_t user = nhl::midjoin::ScoutedUser(base, slot); user && REX_LOAD_U32(user + kPosition) == position) ctx.r3.u64 = user;
}
