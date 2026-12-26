// GM Connected fixes (the league service is online/matchserver/gmconnected.py).
//
// The first advance of a new league: an advance (sub_831746E0(r3, r4 = the league's info:
// period start day/month/year at +76/+80/+84)) plays the league from its date, the league
// calendar's day number (u32 +16 of *0x83BDC000), to the end of the period, and fails unless it
// then is the next period's start. A league that is loaded reads that date from its state 0;
// one just created never does (it stays -1), so its first advance always failed and restored.
// With no date, the advance starts on the period's start (what the server's state 0 says).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/logging.h>
#ifndef __APPLE__
#include <rex/runtime.h>
#else
#include <rex/ppc/recompiled_code.h>
#endif
#ifndef __APPLE__
#include <rex/system/function_dispatcher.h>
#endif
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/gm-connected/gmc32.h"
#include "online/client/gm-connected/gmc_perf.h"

// sub_82A1AC98 reads the year's picks from this 16-byte array. Older
// services assigned every pick on the way into the final priority period.
bool nhl::gmc::DraftComplete(uint8_t* base, uint32_t picks, uint32_t count) {
  if (!nhl_gmc32 || nhl_gmc32_offline || count != 224 || REX_LOAD_U32(picks + 8) != count) return false;
  const uint32_t rows = REX_LOAD_U32(picks + 12);
  if (!rows) return false;
  for (uint32_t i = 0; i < count; ++i) {
    if (static_cast<int32_t>(REX_LOAD_U32(rows + 16 * i + 8)) < 0) return false;
  }
  return true;
}

// The priority screen resolves the entire board synchronously. Right after an
// advance the hub has not necessarily paged in the unowned players yet, so
// each miss would block on player/<id>/info (over a thousand round trips).
// Use the game's normal team/-1/players loader, including its already-loaded
// check. Individual misses still take the original lookup path.
void nhl::gmc::LoadDraftProspects(PPCContext& ctx, uint8_t* base) {
  if (!kFastAdvance || advancing || !ctx.r3.u8) return;
  PPCContext call = ctx;
  call.r1.u64 = ctx.r1.u32 - 256;
  const uint32_t loader = call.r1.u32 + 96;
  call.r3.u64 = loader;
  sub_82B0DBA8(call, base);
  call.r3.u64 = loader;
  call.r4.s64 = -1;
  call.r5.u64 = 1;
  sub_82B347B0(call, base);
  call.r3.u64 = loader;
  sub_82B0DC20(call, base);
}

namespace {
// Only the full season creation loop (32 teams x 84 games / 2). The guest ignores
// individual returns here and reads the populated calendar after the loop.
constexpr uint32_t kSeasonGames = 1344;
constexpr uint32_t kPageSize = 32;
constexpr uint32_t kPageBytes = 10240;
using ScheduleRow = std::array<uint32_t, 10>;

struct SeasonUpload {
  uint32_t remaining = 0;
  uint32_t count = 0;
  uint32_t sent = 0;
  uint32_t serializer = 0;
  bool disabled = false;
  bool posting = false;
  bool serialized = false;
  bool accepted = false;
  std::array<ScheduleRow, kPageSize> rows{};
  std::string body;

  void Encode() {
    body = R"({"schedule":[)";
    for (uint32_t i = 0; i < count; ++i) {
      const auto& g = rows[i];
      if (i) body += ',';
      fmt::format_to(std::back_inserter(body),
                     R"({{"awayTeamId":{},"day":{},"month":{},"year":{},"homeTeamId":{},)"
                     R"("league":{},"round":{},"status":{},"competitionId":{},"gameId":{}}})",
                     g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9]);
    }
    body += "]}";
  }

  bool Matches(uint8_t* base, uint32_t vector) const {
    const uint32_t start = REX_LOAD_U32(vector);
    const uint32_t end = REX_LOAD_U32(vector + 4);
    if (!start || end < start || end - start != count * sizeof(ScheduleRow)) return false;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t row = start + i * sizeof(ScheduleRow);
      for (uint32_t j = 0; j < 9; ++j) {
        if (REX_LOAD_U32(row + j * 4) != rows[i][j]) return false;
      }
      const uint32_t id = REX_LOAD_U32(row + 36);
      if (id > INT32_MAX) return false;
      for (uint32_t j = 0; j < i; ++j) {
        if (id == REX_LOAD_U32(start + j * sizeof(ScheduleRow) + 36)) return false;
      }
    }
    return true;
  }
};

thread_local SeasonUpload* season = nullptr;
}  // namespace

REX_EXTERN(__imp__sub_82A0DB08);
extern "C" REX_FUNC(sub_82A0DB08) {
  if (!nhl::gmc::kFastAdvance) return __imp__sub_82A0DB08(ctx, base);
  SeasonUpload upload;
  auto* previous = season;
  season = &upload;
  const auto start = std::chrono::steady_clock::now();
  __imp__sub_82A0DB08(ctx, base);
  season = previous;
  if (upload.sent || upload.disabled) {
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REXLOG_INFO("[gmc] season schedule: {} batches, fallback={}, {} ms", upload.sent,
                upload.disabled, std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
  }
}

// The game still constructs every online row from its original calendar entry.
REX_EXTERN(__imp__sub_82BECC58);
extern "C" REX_FUNC(sub_82BECC58) {
  if (!season || season->disabled || season->remaining || uint32_t(ctx.lr) != 0x82A0E424 ||
      ctx.r17.u32 != kSeasonGames)
    return __imp__sub_82BECC58(ctx, base);
  season->remaining = ctx.r29.u32;
  __imp__sub_82BECC58(ctx, base);
  season->remaining = 0;
}

REX_EXTERN(__imp__sub_831141F8);
extern "C" REX_FUNC(sub_831141F8) {
  auto* s = season;
  if (!s || !s->remaining || s->disabled || s->posting || uint32_t(ctx.lr) != 0x82BECEE8 ||
      ctx.r6.u32 != 1)
    return __imp__sub_831141F8(ctx, base);

  const uint32_t input = ctx.r5.u32;
  auto& row = s->rows[s->count++];
  for (uint32_t j = 0; j < row.size(); ++j) row[j] = REX_LOAD_U32(input + 4 * j);
  // Restrict the wire format to fresh, regular-season adds for one competition.
  // Unexpected input (including signed sentinel values) uses the game's encoder.
  const bool regular = row[5] == 0 && row[6] == 0 && row[7] == 0 && row[9] == 0 &&
                       row[8] == s->rows[0][8] && row[8] == ctx.r4.u32 && ctx.r4.s32 > 0 &&
                       *std::max_element(row.begin(), row.end()) <= INT32_MAX;
  if (regular && s->count < kPageSize && s->remaining > 1) {
    ctx.r3.u64 = 0;
    return;
  }

  s->serialized = s->accepted = false;
  PPCContext post = ctx;
  if (regular) {
    s->Encode();
    s->posting = true;
    __imp__sub_831141F8(post, base);
    s->posting = false;
  }
  if (s->accepted) {
    ++s->sent;
    ctx.r3.u64 = post.r3.u64;
  } else {
    // Older services may only echo one row. Re-adding the same schedule slot
    // preserves its ID. Replay just this page, then use stock calls for the rest.
    s->disabled = true;
    for (uint32_t i = 0; i < s->count; ++i) {
      for (uint32_t j = 0; j < row.size(); ++j) REX_STORE_U32(input + 4 * j, s->rows[i][j]);
      PPCContext single = ctx;
      if (i + 1 != s->count) single.r4.u64 = s->rows[i][8];
      __imp__sub_831141F8(single, base);
      if (i + 1 == s->count) ctx.r3.u64 = single.r3.u64;
    }
  }
  s->count = 0;
}

// Give the request and decoded response the same capacity as the transport
// scratch buffer. Leave authentication, compression and parsing to the guest.
REX_EXTERN(__imp__sub_83113030);
extern "C" REX_FUNC(sub_83113030) {
  if (!season || !season->posting || season->serializer || uint32_t(ctx.lr) != 0x83114314)
    return __imp__sub_83113030(ctx, base);
  const uint32_t sp = ctx.r1.u32;
  if (!std::strstr(reinterpret_cast<const char*>(base + ctx.r3.u32), "/schedule/add/game") ||
      REX_LOAD_U32(sp + 84) != 2048 || REX_LOAD_U32(sp + 92) != kPageBytes ||
      REX_LOAD_U32(sp + 100) != 1024 || season->body.size() >= kPageBytes) {
    ctx.r3.u64 = 0;
    return;
  }
  season->serializer = ctx.r4.u32;
  REX_STORE_U32(sp + 84, kPageBytes);
  REX_STORE_U32(sp + 100, kPageBytes);
  __imp__sub_83113030(ctx, base);
  REX_STORE_U32(sp + 84, 2048);
  REX_STORE_U32(sp + 100, 1024);
  season->serializer = 0;
}

REX_EXTERN(__imp__sub_8316F630);
extern "C" REX_FUNC(sub_8316F630) {
  const uint32_t buffer = ctx.r4.u32;
  const bool replace = season && season->posting && season->serializer == ctx.r3.u32 &&
                       uint32_t(ctx.lr) == 0x831131F0 && ctx.r5.u32 == kPageBytes;
  const auto previous = nhl::gmc::writer;
  if (nhl::gmc::advancing) nhl::gmc::writer = {buffer, ctx.r5.u32, 0};
  __imp__sub_8316F630(ctx, base);
  nhl::gmc::writer = previous;
  if (replace && ctx.r3.u8) {
    std::memcpy(base + buffer, season->body.c_str(), season->body.size() + 1);
    season->serialized = true;
  }
}

// The original callback already iterates a vector. Publish only a complete,
// ordered reply with the original fields and a distinct assigned ID per game.
REX_EXTERN(__imp__sub_83179A68);
extern "C" REX_FUNC(sub_83179A68) {
  if (season && season->posting && !season->serializer && uint32_t(ctx.lr) == 0x83114358) {
    if (!season->serialized || !season->Matches(base, ctx.r5.u32)) {
      ctx.r3.u64 = 0;
      return;
    }
    season->accepted = true;
  }
  __imp__sub_83179A68(ctx, base);
}

// A club without a salary cap record stays out of the salary cap table.
//
// sub_82B5F560(r3 = SalaryCapManager, *0x83BDC414; r4 = team) works out a club's record again after its roster changed.
// The table has a record of 332 bytes for each NHL team. The roster clean-up sub_829A8808 asks for any club whose key is
// below the number of NHL teams, and a club outside the NHL's system has a negative key (-1 to -24): when one of its
// players retired at the season's end, the record was written in front of the table, over up to 8 KB of other objects.
// One of them was the league's event list (*0x83BDCAB0), so the game crashed when the league was next loaded or left
// (sub_82BB5D60, a call through its overwritten vtable). Offline franchises run the same code.
REX_EXTERN(__imp__sub_82B5F560);
extern "C" REX_FUNC(sub_82B5F560) {
  if (ctx.r4.u32 < uint32_t(GMC32(30, 32))) return __imp__sub_82B5F560(ctx, base);
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 8)
    REXLOG_INFO("[gmc] club {} has no salary cap record: nothing to work out (lr {:08X})", int32_t(ctx.r4.u32),
                uint32_t(ctx.lr));
}

// gmc32_sub_831746E0: the game's, with the 32-team change (tools/codegen/gmc32_gen.py).
REX_EXTERN(gmc32_sub_831746E0);
void GmcTraceAdvance(uint8_t* base, uint32_t info, bool after);  // gmc_trace.cpp

namespace {
constexpr uint32_t kCalendar = 0x83BDC000;  // the league calendar (sub_82AF8BF0)
constexpr uint32_t kToday = 16;
// The day a new GM Connected league begins (online/matchserver/gmconnected.py: its state 0, 2015-09-26).
constexpr uint32_t kLeagueStart = 42271;

// Days from 1900-01-01 (the game's day numbers: 2015-09-11 is 42256) to a date.
int32_t DayNumber(int32_t year, int32_t month0, int32_t day0) {
  // days_from_civil (Howard Hinnant), 1900-01-01 = 0.
  const int32_t m = month0 + 1, d = day0 + 1;
  const int32_t y = year - (m <= 2);
  const int32_t era = (y >= 0 ? y : y - 399) / 400;
  const int32_t yoe = y - era * 400;
  const int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 693901;  // 693901: 1900-01-01 is day 0
}
}  // namespace

// A new league's date until its first advance (see sub_831D0FF8): a guess, which that advance
// replaces with the period's start.
uint32_t g_guessed_today = 0;

extern "C" REX_FUNC(sub_831746E0) {
  const uint32_t calendar = REX_LOAD_U32(kCalendar), info = ctx.r4.u32;
  const int32_t now = calendar ? int32_t(REX_LOAD_U32(calendar + kToday)) : 0;
  if (calendar && info && (now == -1 || (g_guessed_today && uint32_t(now) == g_guessed_today))) {
    g_guessed_today = 0;
    const int32_t year = int32_t(REX_LOAD_U32(info + 84)), month = int32_t(REX_LOAD_U32(info + 80)),
                  day = int32_t(REX_LOAD_U32(info + 76));
    if (year > 1900 && month >= 0 && month < 12 && day >= 0 && day < 31) {
      const int32_t today = DayNumber(year, month, day);
      REX_STORE_U32(calendar + kToday, uint32_t(today));
      REXLOG_INFO("[gmc] advance: the new league's date set to {} ({}-{}-{})", today, year, month + 1, day + 1);
    }
  }
  GmcTraceAdvance(base, info, false);
  const auto before = nhl::gmc::timings;
  const auto start = std::chrono::steady_clock::now();
  const bool previous = nhl::gmc::advancing;
  nhl::gmc::advancing = nhl::gmc::kFastAdvance;
  gmc32_sub_831746E0(ctx, base);
  nhl::gmc::advancing = previous;
  const auto elapsed = std::chrono::steady_clock::now() - start;
  const auto& after = nhl::gmc::timings;
  const auto ms = [](auto d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
  REXLOG_INFO("[gmc] advance timing: fast={} total={} ms, {} blocking requests={} ms, reply reader={} ms",
              nhl::gmc::kFastAdvance, ms(elapsed), after.requests - before.requests,
              ms(after.waiting - before.waiting), ms(after.reading - before.reading));
  GmcTraceAdvance(base, info, true);
}

// The game simulation's weighted pick, sub_82A57778(r3 = weights, r4 = count, r5 = their total)
// -> an index: a random draw below the total, then the weights in turn. Its callers trust it, and
// an advance (the commissioner's game simulating the league's games) died on what it does with
// odd candidates: a total of 0 divides by zero (sub_82A57670 traps), an index of `count` (the
// draw past the weights) reads a player past the ones on the ice, and the puck carrier pick
// (sub_82989A78) draws again for as long as it gets the carrier back, which never ends when he
// is the only one with a weight. So: no draw on a total of 0, the index kept below `count`, and
// after 32 identical draws in a row the next candidate instead.
REX_EXTERN(__imp__sub_82A57778);
extern "C" REX_FUNC(sub_82A57778) {
  static thread_local uint32_t last_weights = 0, last_result = 0, repeats = 0;
  const uint32_t weights = ctx.r3.u32;
  const int32_t count = int32_t(ctx.r4.u32), total = int32_t(ctx.r5.u32);
  if (count <= 0) {
    ctx.r3.u64 = 0;
    return;
  }
  if (total <= 0) {
    ctx.r3.u64 = 0;
  } else {
    __imp__sub_82A57778(ctx, base);
    if (int32_t(ctx.r3.u32) >= count || int32_t(ctx.r3.u32) < 0) ctx.r3.u64 = uint64_t(count - 1);
  }
  if (weights == last_weights && ctx.r3.u32 == last_result) {
    if (++repeats >= 32) {
      repeats = 0;
      ctx.r3.u64 = uint64_t((last_result + 1) % uint32_t(count));
    }
  } else {
    repeats = 0;
  }
  last_weights = weights;
  last_result = ctx.r3.u32;
}

// The simulation's position draw, sub_82A5C4D0(r3 = the draw table, r4, r5) -> a position (0 C,
// 1 LW, 2 RW, 3 LD, 4 RD), which sub_8298A438 then looks for among a side's players on the
// ice, drawing again until it finds one. A side killing a penalty with four (C, LW, LD, RD)
// has no right wing, and in a league advance the draw kept asking for one: the advance never
// ended. After 32 draws in a row from the same caller, the next ones walk the positions in turn,
// which reaches one that is on the ice. (The count starts again with every sub_8298A438.)
void GmcTracePositions(uint8_t* base, uint32_t sim);  // gmc_trace.cpp
static thread_local uint32_t g_position_draws = 0;
static thread_local int g_in_position_search = 0;
REX_EXTERN(__imp__sub_8298A438);
extern "C" REX_FUNC(sub_8298A438) {
  const uint32_t sim = ctx.r3.u32;
  GmcTracePositions(base, sim);
  // A side with nobody counted on the ice (it happened in simulated overtime) has no one to
  // find: the event is left out.
  for (uint32_t side = 0; side < 2; ++side) {
    if (int32_t(REX_LOAD_U32(sim + (4509 + side) * 4)) <= 0 || int32_t(REX_LOAD_U32(sim + 18036 + side * 4)) <= 0) {
      static int logged = 0;
      if (logged++ < 20) REXLOG_WARN("[gmc] simulation: side {} has nobody on the ice; event skipped", side);
      return;
    }
  }
  g_position_draws = 0;
  ++g_in_position_search;
  __imp__sub_8298A438(ctx, base);
  --g_in_position_search;
}
REX_EXTERN(__imp__sub_82A5C4D0);
extern "C" REX_FUNC(sub_82A5C4D0) {
  if (g_in_position_search && ++g_position_draws > 32) {
    ctx.r3.u64 = uint64_t(g_position_draws % 5);
    return;
  }
  __imp__sub_82A5C4D0(ctx, base);
}

// The end of an advance: it has played the period's games, which moved the league's date (the
// calendar's +16) on past the period, and it compares that date with "the period's start" from
// the league's info (sub_82E27EC0(out, year, month, day) called at 0x83175870 makes its day
// number). A GM Connected league's date and period are the server's (online/matchserver/
// gmconnected.py moves them at tickprocessing start and end), so that comparison could never
// hold and every advance restored the league. The comparison is made to hold: the start it
// reads is the league's date.
REX_EXTERN(__imp__sub_82E27EC0);
extern "C" REX_FUNC(sub_82E27EC0) {
  const uint32_t out = ctx.r3.u32, lr = uint32_t(ctx.lr);
  __imp__sub_82E27EC0(ctx, base);
  if (lr != 0x83175874) return;
  const uint32_t calendar = REX_LOAD_U32(kCalendar);
  if (!calendar) return;
  const uint32_t today = REX_LOAD_U32(calendar + kToday);
  REXLOG_INFO("[gmc] advance: played up to day {} (the period began {})", int32_t(today), int32_t(REX_LOAD_U32(out)));
  REX_STORE_U32(out, today);
}

// A player's overall: sub_82B1FAC8(r3 = player record, r4 = mode) works it out from the record's
// first rating set (+130: overall and 32 ratings) and the rating weights of the player's position
// and style (sub_82A66610 sums the table at +212 of *0x83BD8464, sub_82A66948 makes it 0..63, value
// - 36). Each player of a GM Connected league reply (sub_831D0FF8) gets his overall (p_overall /
// g_overall, +130) replaced with that. The league service fills that set (delta_p_* / delta_g_*,
// online/matchserver/gmconnected.py served_player); a player who still came out 0 (36 on screen)
// keeps the overall the service sent, still at +130 then. Offline records hold 0 there.
REX_EXTERN(__imp__sub_82B1FAC8);
extern "C" REX_FUNC(sub_82B1FAC8) {
  const uint32_t record = ctx.r3.u32;
  __imp__sub_82B1FAC8(ctx, base);
  if (ctx.r3.u32 != 0 || !record) return;
  const uint8_t sent = REX_LOAD_U8(record + 130);
  if (sent == 0 || sent > 63) return;
  static int logged = 0;
  if (logged++ < 3) REXLOG_INFO("[gmc] overall: computed 0, keeping the league's {}", sent);
  ctx.r3.u64 = sent;
}

// A player's age is the league's date (the calendar's +16) less his birthday. A league just made
// has no date until its first advance (it stays -1, see sub_831746E0), so every age the hub
// showed in the meantime was in the millions. sub_831D0FF8 (r3 = the player a league reply
// read) runs as each player arrives: a league without a date gets the day a new league begins
// then, which its first advance puts right.
REX_EXTERN(__imp__sub_831D0FF8);
extern "C" REX_FUNC(sub_831D0FF8) {
  if (const uint32_t calendar = REX_LOAD_U32(kCalendar);
      calendar && int32_t(REX_LOAD_U32(calendar + kToday)) == -1) {
    REX_STORE_U32(calendar + kToday, kLeagueStart);
    g_guessed_today = kLeagueStart;
    REXLOG_INFO("[gmc] the new league has no date yet: day {} until its first advance", kLeagueStart);
  }
  __imp__sub_831D0FF8(ctx, base);
}

// sub_8316D6B8(r3 = error 1..11) shows a league service error ("This RinkSide server is
// currently not available": the game words them all alike; tools/content/roster_default.py adds the
// cause). Logged with its caller, so a player's log says which request failed and why.
REX_EXTERN(__imp__sub_8316D6B8);
namespace {
// Set while a request that is about to be made again runs (sub_82A30F58 below): its error is kept, not shown.
thread_local bool g_hold_error = false;
thread_local int32_t g_held_error = 0;
// "You are leaving GM Connected for the game you accepted" (sub_8313C780): its OK leaves the league and joins.
constexpr uint32_t kErrorAcceptedGame = 9;
// When it was last shown (steady_clock ms), or long ago.
std::atomic<int64_t> g_accepted_game_at{INT64_MIN / 2};
int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}  // namespace
extern "C" REX_FUNC(sub_8316D6B8) {
  if (g_hold_error) {
    g_held_error = int32_t(ctx.r3.u32);
    return;
  }
  if (ctx.r3.u32 == kErrorAcceptedGame) g_accepted_game_at = SteadyMs();
  REXLOG_WARN("[gmc] league service error {} shown (caller {:08X})", int32_t(ctx.r3.u32), uint32_t(ctx.lr));
  __imp__sub_8316D6B8(ctx, base);
}

// An invite accepted in one's own GM Connected lobby joins the game.
//
// Two GMs who both chose "Play against User team" each sat in a lobby of their own. Accepting the other's invite there
// shows the message above, and leaves the lobby in the same frame; the lobby's own "Your opponent has left the match"
// (PLAYER_LEFT, about this console's player) then closed the message, whose OK is what goes on. The invite waited for
// ever behind an empty screen.
//
// The two senders of that alert are methods of the lobby's session listener: sub_82EA3680(r3, r4 = reason, 6 =
// PLAYER_LEFT) and sub_82EA3A90(r3, r4, r5 = change, 1 = PLAYER_LEFT). It is dropped while the message is new.
//
// Ways this can go wrong, and what is done:
// - The opponent really leaves just then: the message is up and this console is leaving too, so nothing is lost.
// - The message is shown from the hub, with no lobby: no alert comes, and the window is over before one could be made.
// - Any other mode: the message is GM Connected's alone, so the alert is as it was.
REX_EXTERN(__imp__sub_82EA3680);
REX_EXTERN(__imp__sub_82EA3A90);
namespace {
constexpr int64_t kLeavingForGameMs = 3000;  // the alert came 16 ms after the message
bool DropPlayerLeft() {
  const int64_t since = SteadyMs() - g_accepted_game_at.load();
  if (since > kLeavingForGameMs) return false;
  REXLOG_INFO("[gmc] own lobby left for an accepted invite: its player-left alert dropped ({} ms after)", since);
  return true;
}
}  // namespace
extern "C" REX_FUNC(sub_82EA3680) {
  if (ctx.r4.u32 == 6 && DropPlayerLeft()) return;
  __imp__sub_82EA3680(ctx, base);
}
extern "C" REX_FUNC(sub_82EA3A90) {
  if (ctx.r5.u32 == 1 && DropPlayerLeft()) return;
  __imp__sub_82EA3A90(ctx, base);
}

// The league service request itself: sub_83193BA0 sends one and waits for it (r3 -> 0 when a
// reply came, else the transport failed: no connection, the 15 s timeout, an HTTP error). Its
// caller (sub_82B08600) tries three times, then shows error 2. A failure, or a slow reply, is
// logged with how long it took, so a player's log says which way it went.
REX_EXTERN(__imp__sub_83193BA0);
REX_EXTERN(gmc32_sub_83193BA0);
extern "C" REX_FUNC(sub_83193BA0) {
  const auto started = std::chrono::steady_clock::now();
  const uint32_t lr = uint32_t(ctx.lr);
  if (nhl::gmc::kFastAdvance) gmc32_sub_83193BA0(ctx, base);
  else __imp__sub_83193BA0(ctx, base);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  ++nhl::gmc::timings.requests;
  nhl::gmc::timings.waiting += elapsed;
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
  if (ctx.r3.u32 != 0 || ms >= 3000)
    REXLOG_WARN("[gmc] league request -> {} after {} ms (caller {:08X})", int32_t(ctx.r3.u32), ms, lr);
}

// A GM Connected game is made (sub_82A35DF0) with both teams' rosters read again from the league service
// (sub_82A30F58(r3, r4 = team ids, r5 = the rosters), called at 0x82A365FC). The game does not look at the result:
// after a failure it went on with the rosters this console had, which may be older than the league's. The request makes
// three tries itself, then shows the error and leaves the service. For this one call a lost connection (error 2) now
// gets up to two more rounds before the error is shown; none starts after kRosterRetryLimit, since the opponent waits.
// A failed round leaves the caller's rosters as they were. In a head-to-head game that is no desync: each console sends
// its own team's record to the other (sub_832148F0, sub_82C37508), so both play the same two teams.
REX_EXTERN(__imp__sub_82A30F58);
namespace {
constexpr uint32_t kMakeGameRosters = 0x82A36600;  // the return address in sub_82A35DF0
constexpr int kRosterRounds = 3;
constexpr auto kRosterRetryLimit = std::chrono::seconds(20);
constexpr int32_t kErrorConnection = 2;
}  // namespace
extern "C" REX_FUNC(sub_82A30F58) {
  if (uint32_t(ctx.lr) != kMakeGameRosters) {
    __imp__sub_82A30F58(ctx, base);
    return;
  }
  const PPCRegister r3 = ctx.r3, r4 = ctx.r4, r5 = ctx.r5;
  const auto started = std::chrono::steady_clock::now();
  for (int round = 1;; ++round) {
    const bool last = round == kRosterRounds;
    ctx.r3 = r3;
    ctx.r4 = r4;
    ctx.r5 = r5;
    ctx.lr = kMakeGameRosters;
    g_held_error = 0;
    g_hold_error = !last;
    __imp__sub_82A30F58(ctx, base);
    g_hold_error = false;
    if (ctx.r3.u32 & 0xFF) return;
    const bool again = !last && g_held_error == kErrorConnection &&
                       std::chrono::steady_clock::now() - started < kRosterRetryLimit;
    REXLOG_WARN("[gmc] the game's rosters were not read (round {}, error {}): {}", round, g_held_error,
                again ? "asked again" : "the game goes on with the rosters this console has");
    if (again) continue;
    if (g_held_error) {  // held back above: show it now, as the request would have
      const PPCRegister result = ctx.r3;
      ctx.r3.s64 = g_held_error;
      ctx.lr = kMakeGameRosters;
      sub_8316D6B8(ctx, base);
      ctx.r3 = result;
    }
    return;
  }
}

// The two reply handlers' failure callbacks that say "not available (error: connection)" on
// their own (vtable slots at 0x8217593C and 0x8217ACE4, not through sub_8316D6B8).
void GmcLogFailureCallback(uint8_t* base, const char* name, uint32_t self, uint32_t lr);
#define GMC_FAILURE_CALLBACK(fn)                                   \
  REX_EXTERN(__imp__##fn);                                         \
  extern "C" REX_FUNC(fn) {                                        \
    GmcLogFailureCallback(base, #fn, ctx.r3.u32, uint32_t(ctx.lr));\
    __imp__##fn(ctx, base);                                        \
  }
GMC_FAILURE_CALLBACK(sub_831A9920)
GMC_FAILURE_CALLBACK(sub_831F6388)

// The draft's order (sub_82B741E8 makes a new draft, then sub_82A2ED68(r4 year, r5 round 1's order,
// r6 the later rounds', r7 the number of teams) posts it): it indexes a table per team by each
// place's team, so a place left unfilled (an order of fewer teams than the count: teams that
// missed the playoffs and playoff teams not adding up to it) wrote past the table and crashed the
// game. Each order is logged; a place holding no team, or a team twice, gets the teams missing from
// it, in team order.
REX_EXTERN(__imp__sub_82A2ED68);
namespace {
void FillOrder(uint8_t* base, uint32_t order, uint32_t teams, const char* which) {
  if (!order || teams == 0 || teams > 64) return;
  bool seen[64] = {};
  std::string list;
  int bad = 0;
  for (uint32_t i = 0; i < teams; ++i) {
    const int32_t t = int32_t(REX_LOAD_U32(order + 4 * i));
    list += fmt::format(" {}", t);
    if (t < 0 || uint32_t(t) >= teams || seen[t]) {
      ++bad;
      REX_STORE_U32(order + 4 * i, 0xFFFFFFFFu);
    } else {
      seen[t] = true;
    }
  }
  REXLOG_INFO("[gmc] draft order ({}, {} teams):{}", which, teams, list);
  if (!bad) return;
  uint32_t next = 0;
  for (uint32_t i = 0; i < teams; ++i) {
    if (REX_LOAD_U32(order + 4 * i) != 0xFFFFFFFFu) continue;
    while (next < teams && seen[next]) ++next;
    if (next >= teams) break;
    REX_STORE_U32(order + 4 * i, next);
    seen[next] = true;
  }
  REXLOG_WARN("[gmc] draft order ({}): {} places without a team filled with the teams missing from it", which, bad);
}
}  // namespace
extern "C" REX_FUNC(sub_82A2ED68) {
  FillOrder(base, ctx.r5.u32, ctx.r7.u32, "round 1");
  FillOrder(base, ctx.r6.u32, ctx.r7.u32, "later rounds");
  __imp__sub_82A2ED68(ctx, base);
}

// A team's draft picks (sub_82A2DB40(r3 = list, r4 = team) -> their count): it fills the list (+8 count,
// +12 an array of 16 bytes a pick: u16 year at +0, round +2, overall pick +3, from team +4, owner +5,
// player +8) in the league table's order, and the table keeps a year's picks at (year mod 6) x 224. So the
// trade screens listed 2020's and 2021's picks before 2016's. In GM Connected they are listed by year,
// round and pick (every caller takes the entries one by one, so only their order changes).
REX_EXTERN(__imp__sub_82A2DB40);
extern "C" REX_FUNC(sub_82A2DB40) {
  const uint32_t list = ctx.r3.u32;
  __imp__sub_82A2DB40(ctx, base);
  if (!nhl_gmc32 || !list) return;
  const uint32_t count = REX_LOAD_U32(list + 8), array = REX_LOAD_U32(list + 12);
  if (count < 2 || count > 2048 || !array) return;
  struct Pick {
    uint8_t bytes[16];
    uint32_t order() const { return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) | (bytes[2] << 8) | bytes[3]; }
  };
  std::vector<Pick> picks(count);
  for (uint32_t i = 0; i < count; ++i)
    for (uint32_t b = 0; b < 16; ++b) picks[i].bytes[b] = REX_LOAD_U8(array + i * 16 + b);
  std::stable_sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.order() < b.order(); });
  for (uint32_t i = 0; i < count; ++i)
    for (uint32_t b = 0; b < 16; ++b) REX_STORE_U8(array + i * 16 + b, picks[i].bytes[b]);
}

// The league's event log (*0x83BDCAB0, made by sub_82BBAF58) calls every listener's method 1 for each record
// it commits (sub_82BB7480): entries of 8 bytes from +16 of the log, {object, priority}, their number a
// global (0x83BDCAB4). Six listeners register when a league loads (sub_82BB5DD8) and none is removed. In a
// commissioner's game that had run since before the Entry Draft, the entries were found empty while the count
// still said 6 (what empties them is not known: not the log's own clear or set-up, not a memset, and not on
// every run), so the CPU GMs' signing of drafted prospects (sub_82B9B108) called methods of null objects:
// #182, "Call to invalid or unregistered function at guest address 0x00001101" in the first free agency
// advance after the draft. So a commit notifies only the log's leading callable listeners: the count is
// lowered for that call and put back.
namespace {
constexpr uint32_t kEventListenerCount = 0x83BDCAB4;
constexpr uint32_t kEventListeners = 16;  // in a log: {object, priority} x the count

#ifdef __APPLE__
bool Callable(uint8_t* base, decltype(&rex::ppc::ResolveFunction) dispatcher, uint32_t object) {
#else
bool Callable(uint8_t* base, rex::runtime::FunctionDispatcher* dispatcher, uint32_t object) {
#endif
  if (object < 0x40000000 || object >= 0xC0000000) return false;
  const uint32_t vtable = REX_LOAD_U32(object);
  if (vtable < 0x82000000 || vtable >= 0x84000000) return false;
  const uint32_t method = REX_LOAD_U32(vtable + 4);
#ifdef __APPLE__
  return method && dispatcher(method);
#else
  return method && dispatcher->GetFunction(method);
#endif
}
}  // namespace

REX_EXTERN(__imp__sub_82BB7480);
extern "C" REX_FUNC(sub_82BB7480) {
  const uint32_t log = ctx.r3.u32;
#ifdef __APPLE__
  auto* dispatcher = &rex::ppc::ResolveFunction;
#else
  auto* dispatcher = rex::Runtime::instance() ? rex::Runtime::instance()->function_dispatcher() : nullptr;
#endif
  const int32_t count = int32_t(REX_LOAD_U32(kEventListenerCount));
  int32_t callable = 0;
  if (log && dispatcher)
    while (callable < count && Callable(base, dispatcher, REX_LOAD_U32(log + kEventListeners + 8 * uint32_t(callable))))
      ++callable;
  if (!log || !dispatcher || callable == count) {
    __imp__sub_82BB7480(ctx, base);
    return;
  }
  static std::atomic<int> reported{0};
  if (reported.fetch_add(1) < 5) {
    std::string bytes;  // the log's head and first listener entries: what wrote over them
    for (uint32_t a = log; a < log + 0x50; a += 4) bytes += fmt::format(" {:08X}", REX_LOAD_U32(a));
    REXLOG_WARN("[gmc] event log {:08X}: {} of its {} listeners callable (main log {:08X}); the rest left out;{}", log,
                callable, count, REX_LOAD_U32(kEventListenerCount - 4), bytes);
  }
  REX_STORE_U32(kEventListenerCount, uint32_t(callable));
  __imp__sub_82BB7480(ctx, base);
  // put the main log's count back (with any listener added meanwhile)
  REX_STORE_U32(kEventListenerCount, uint32_t(count + int32_t(REX_LOAD_U32(kEventListenerCount)) - callable));
}

// Rig only (tools/e2e/bagm_rights_check.ps1 -Env): NHL_TEST_NEW_DRAFT=1 runs the season calendar's "new draft" event (sub_82B4BBC0 at 0x82B4BDFC:
// sub_82B77480 then sub_82B741E8) before the first calendar event of a 32-team league's advance, so the
// Entry Draft's set-up can be watched (NHL_WATCH on the league event log) without playing a season;
// NHL_TEST_CPU_DRAFT=1 then runs the CPU draft (sub_82B6F488: the board set-up and the 7 x 32 picks).
REX_EXTERN(__imp__sub_82B4BBC0);
extern "C" REX_FUNC(sub_82B4BBC0) {
  static const bool test = [] { const char* v = std::getenv("NHL_TEST_NEW_DRAFT"); return v && *v == '1'; }();
  static std::atomic<bool> done{false};
  if (test && nhl_gmc32 && !done.exchange(true)) {
    PPCContext c = ctx;
    c.r1.u64 = uint32_t(ctx.r1.u32 - 512);
    REXLOG_WARN("[gmc] test: the new draft event, before the event {}", ctx.r4.s32);
    sub_82B77480(c, base);
    const uint32_t draft = c.r3.u32;
    sub_82B741E8(c, base);
    REXLOG_WARN("[gmc] test: the new draft event done (event log {:08X}, draft {:08X}, teams {})", REX_LOAD_U32(0x83BDCAB0),
                draft, REX_LOAD_U32(draft + 336));
    if (std::getenv("NHL_TEST_CPU_DRAFT")) {  // then the draft day's CPU draft (sub_82B4BBC0's draft event)
      c.r3.u64 = draft;
      sub_82B6F488(c, base);
      REXLOG_WARN("[gmc] test: the CPU draft done (teams {}, picks {}, +376 {:08X})", REX_LOAD_U32(draft + 336),
                  REX_LOAD_U32(draft + 312), REX_LOAD_U32(draft + 376));
    }
  }
  __imp__sub_82B4BBC0(ctx, base);
}
