// Who plays on which line, for a copy that starts from the players' checkpoint.
//
// A team's record holds its lines twice: the roster's (+38036, the starting goalie at +38086) and the ones the game
// plays with and rewrites as it goes (+38268, sub_833B8D30). The lineup manager (sub_8314D5B0: the line of 5, 4 or 3
// skaters a faceoff puts on) has the power-play and penalty-kill units and, at +228, the roster number each position's
// human had as the match was set up; what no human holds it fills from the units. None of it is in the milestone
// archive. A mid-match joiner's copy sets its match up with nobody in place: its manager held roster 0 five times
// over, and the bytes at +38090 made from it came out the same (prod traces 2026-12-28, every joiner's). While a team
// was short a skater such a copy put other skaters on, or the same ones in other places, and was out of step from that
// faceoff on (games 13259, 13296, 13337, 13415).
#include "online/client/spectating/team_lines.h"

#include <cstdlib>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

namespace nhl::midjoin {
namespace {

constexpr uint32_t kGameData = 0x83BFE99C, kStoreRecords = 0x7C;  // u32 -> u32[2]: the match store's records
constexpr uint32_t kSimRecords = 0x83C1D610;                       // u32 -> the sim's two, one after the other
constexpr uint32_t kTeam = 38520, kLines = 38036, kLinesSize = 464;
constexpr uint32_t kLineupManager = 0x83C175C0;                    // u32 -> 292 bytes (sub_8314D4F0)
constexpr uint32_t kUnits = 84, kUnitsSize = 208;                  // what sub_8314BFB8 fills as the match is set up
static_assert(kTeamLinesSize == 4 * kLinesSize + kUnitsSize);

struct Part {
  const char* name;
  uint32_t at, size;
};

// False when one of them is not there (no match).
bool Parts(uint8_t* base, Part (&parts)[5]) {
  const uint32_t gd = REX_LOAD_U32(kGameData), sim = REX_LOAD_U32(kSimRecords), manager = REX_LOAD_U32(kLineupManager);
  if (!gd || !sim || !manager) return false;
  const uint32_t store[2] = {REX_LOAD_U32(gd + kStoreRecords), REX_LOAD_U32(gd + kStoreRecords + 4)};
  if (!store[0] || !store[1]) return false;
  parts[0] = {"home lines", sim + kLines, kLinesSize};
  parts[1] = {"away lines", sim + kTeam + kLines, kLinesSize};
  parts[2] = {"home stored lines", store[0] + kLines, kLinesSize};
  parts[3] = {"away stored lines", store[1] + kLines, kLinesSize};
  parts[4] = {"lineup manager", manager + kUnits, kUnitsSize};
  return true;
}

// NHL_JOIN_LINES=0 leaves each copy its own lines, as before (a rig shows the difference with it).
const bool g_on = [] { const char* v = std::getenv("NHL_JOIN_LINES"); return !(v && *v == '0'); }();

}  // namespace

TeamLines ReadTeamLines(uint8_t* base) {
  Part parts[5];
  TeamLines out;
  if (!g_on || !Parts(base, parts)) return out;
  for (const Part& p : parts) out.insert(out.end(), REX_RAW_ADDR(p.at), REX_RAW_ADDR(p.at) + p.size);
  return out;
}

void TakeTeamLines(uint8_t* base, const TeamLines& lines, uint32_t x) {
  Part parts[5];
  if (!g_on || lines.size() != kTeamLinesSize || !Parts(base, parts)) return;
  std::string differ;
  size_t from = 0;
  for (const Part& p : parts) {
    uint8_t* const here = REX_RAW_ADDR(p.at);
    int bytes = 0;
    for (uint32_t i = 0; i < p.size; ++i) bytes += here[i] != lines[from + i];
    if (bytes) differ += fmt::format(" {}:{}", p.name, bytes);
    std::memcpy(here, lines.data() + from, p.size);
    from += p.size;
  }
  if (!differ.empty())
    REXLOG_WARN("[lines] checkpoint X {}: our lines differed from the first copy's, using its (part:bytes){}", x, differ);
}

}  // namespace nhl::midjoin
