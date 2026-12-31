// The match report of a copy that joined in progress.
//
// The game writes a line for each user in its table (0x83C172EC: the vtable, then twelve pointers), which it fills
// while a match is set up. A copy that joined has nobody in it that plays now, found no place for them, and sent a
// report without any line (run xp1 2026-12-22): the joiner had no stats and no XP, and the end screen's card waited
// for them ("Adding up your match..."). One who left and came back kept only the "quit" line of those who stayed.
//
// So while such a copy makes its report the table holds the humans of the lineup, which is the same on every copy. Only
// its own player's line goes out: every game reports its own, and this one does not know the others' accounts. Nor does
// it know its own here, so the line has kOwnId and Blaze puts the sender's in (reporting.rs own_line).

#include <array>
#include <cstdint>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_83121570);
REX_EXTERN(__imp__sub_8311BBC0);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C;          // u32: gd (+0x68 / +0x6C the lineups, +124 / +128 the team tables)
constexpr uint32_t kUsers = 0x83C172EC + 4;         // u32[12]
constexpr uint32_t kRecord = 208, kOwner = 92;      // a user, as sub_8313DF60 copies one (+92: 0 this copy's own)
constexpr uint32_t kEntry = 48, kHeld = 0x28;       // a lineup entry: code, name (+4), the skater it holds
constexpr uint32_t kRoster = 556, kPlayer = 624, kNameSize = 25;  // a team table's player: first name, last name
constexpr uint8_t kPosition[6] = {4, 5, 3, 2, 1, 0};  // by entry (C, RW, LW, RD, LD, G): G 0, LD 1, RD 2, LW 3, C 4, RW 5
constexpr uint32_t kReportNames = 8, kReportIds = 392;  // the report object: 12 names of 32 bytes, 12 u64
constexpr uint64_t kOwnId = 1;
constexpr uint32_t kNoLines = 723, kState = 724, kDone = 3;  // the wait for the answer ends at state 2 or 3

int g_own = -1;           // while a report is made: this copy's own place in the table
uint32_t g_records = 0;   // guest memory for the twelve

}  // namespace

bool nhl::midjoin::LineupUser(uint8_t* base, uint32_t user, uint32_t team, uint32_t e) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * team) : 0, table = gd ? REX_LOAD_U32(gd + 124 + 4 * team) : 0;
  if (!lineup || !table) return false;
  const uint32_t at = lineup + kEntry * e, code = REX_LOAD_U32(at), held = REX_LOAD_U32(at + kHeld);
  if (code == 0xFFFFFFFF || held >= 20) return false;
  std::memcpy(REX_RAW_ADDR(user), REX_RAW_ADDR(at + 4), 16);
  std::memcpy(REX_RAW_ADDR(user + 32), REX_RAW_ADDR(table + kRoster + kPlayer * held), kNameSize);
  std::memcpy(REX_RAW_ADDR(user + 57), REX_RAW_ADDR(table + kRoster + kPlayer * held + kNameSize), kNameSize);
  REX_STORE_U32(user + 84, team);
  REX_STORE_U32(user + 88, e);
  REX_STORE_U32(user + kOwner, code == 0 ? 0 : 0xFFFFFFFF);
  REX_STORE_U32(user + 100, kPosition[e]);
  REX_STORE_U32(user + 108, held);
  return true;
}

static void MakeReport(PPCContext& ctx, uint8_t* base) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (!nhl::observer::On() || !nhl::midjoin::Playing() || !gd) return __imp__sub_83121570(ctx, base);
  if (!g_records) g_records = REX_KERNEL_MEMORY()->SystemHeapAlloc(12 * kRecord);
  if (!g_records) return __imp__sub_83121570(ctx, base);
  std::memset(REX_RAW_ADDR(g_records), 0, 12 * kRecord);
  std::array<uint32_t, 12> had{};
  for (uint32_t i = 0; i < 12; ++i) {
    had[i] = REX_LOAD_U32(kUsers + 4 * i);
    REX_STORE_U32(kUsers + 4 * i, 0);
  }
  int n = 0;
  for (uint32_t team = 0; team < 2; ++team) {
    for (uint32_t e = 0; e < 6; ++e) {
      const uint32_t user = g_records + kRecord * uint32_t(n);
      if (!nhl::midjoin::LineupUser(base, user, team, e)) continue;
      REX_STORE_U32(kUsers + 4 * uint32_t(n), user);
      if (REX_LOAD_U32(user + kOwner) == 0) g_own = n;
      ++n;
    }
  }
  const uint32_t report = ctx.r3.u32;
  REXLOG_INFO("[midjoin] match report: {} humans, this copy's player at {} (flags {} {} {} {})", n, g_own, REX_LOAD_U8(report + 720),
              REX_LOAD_U8(report + 721), REX_LOAD_U8(report + 722), REX_LOAD_U8(report + 723));
  __imp__sub_83121570(ctx, base);
  REXLOG_INFO("[midjoin] match report made{}", REX_LOAD_U8(report + 723) ? ", without a line" : "");
  g_own = -1;
  for (uint32_t i = 0; i < 12; ++i) REX_STORE_U32(kUsers + 4 * i, had[i]);
}

// r3 the report object, r4 the match's result: makes the report and sends it.
extern "C" REX_FUNC(sub_83121570) {
  const uint32_t report = ctx.r3.u32;
  MakeReport(ctx, base);
  // A match that ends because every opponent left has no line to send, yet the end of the match (sub_829F1918) waits
  // up to 30 s for the server's answer to it, on "Please Wait", before it says what happened.
  if (nhl::midjoin::OpponentsLeft() && REX_LOAD_U8(report + kNoLines)) {
    REXLOG_INFO("[midjoin] no report to wait for (state {})", REX_LOAD_U32(report + kState));
    REX_STORE_U32(report + kState, kDone);
  }
}

// r3 the report object: puts in every user's name, team and numbers.
extern "C" REX_FUNC(sub_8311BBC0) {
  const uint32_t report = ctx.r3.u32;
  __imp__sub_8311BBC0(ctx, base);
  if (g_own < 0) return;
  for (int i = 0; i < 12; ++i) {
    if (i != g_own) REX_STORE_U8(report + kReportNames + 32 * uint32_t(i), 0);  // no name, no line
    REX_STORE_U64(report + kReportIds + 8 * uint32_t(i), i == g_own ? kOwnId : 0);
  }
}
