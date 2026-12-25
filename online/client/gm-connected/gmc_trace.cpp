// GM Connected (dev): with NHL_GMC_TRACE=1, log what the game's JSON reader makes of each
// league service reply.
//
// sub_8312D960(r3 = reply handler, r4 = text, r5 = length, r6 = field descriptor) reads one
// reply into the handler's records. The descriptor lists containers {name, ?, parent} and
// fields {parent container, key, ...}; a key that is not under the current container stops
// the read (error 10000), so the server's JSON must use the game's own keys exactly.
//
// Not dev only: the players page's organisation (2026-12-04 reports, documentation/investigations/2026-12-04/
// index.md). The reply handler sub_82B2E6E8 reads a page with sub_82B2C268(loader, reply, &count, &org), which
// sets org only from a player of the page; a short page marks org's players loaded in the league service's
// completion bytes (sub_82A079C0: u8[service + 61 + org]). An empty page left org as stack garbage and that
// store went anywhere (0.31.11: an access violation at 82A079C8, two reports on one GM Connected league). The
// organisation each loader last asked for (sub_82AFFF70) is now put in org before the read, so an empty page
// marks the organisation that was asked for, as a short page of it does. NHL_GMC_EMPTY_PAGE_ORG=0 turns it off.

#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/gm-connected/gmc_perf.h"
#include "shared/diagnostics/dev_watch.h"

REX_EXTERN(__imp__sub_8312D960);
REX_EXTERN(gmc32_sub_8312D960);

namespace {
bool Tracing() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_GMC_TRACE");
    return v && *v && *v != '0';
  }();
  return on;
}

bool EmptyPageOrgOn() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_GMC_EMPTY_PAGE_ORG");
    return !(v && *v == '0');
  }();
  return on;
}
std::mutex g_org_mu;
std::unordered_map<uint32_t, int32_t> g_asked_org;  // list loader -> organisation of its last page request
}  // namespace

extern "C" REX_FUNC(sub_8312D960) {
  const uint32_t text = ctx.r4.u32, length = ctx.r5.u32, descriptor = ctx.r6.u32;
  std::string head;
  if (Tracing()) {
    for (uint32_t i = 0; i < length && i < 160 && text; ++i) {
      const char c = char(REX_LOAD_U8(text + i));
      head += (c >= 32 && c < 127) ? c : '.';
    }
  }
  const auto start = std::chrono::steady_clock::now();
  if (nhl::gmc::kFastAdvance) gmc32_sub_8312D960(ctx, base);
  else __imp__sub_8312D960(ctx, base);
  nhl::gmc::timings.reading += std::chrono::steady_clock::now() - start;
  if (!Tracing()) return;
  REXLOG_INFO("[gmc] read {} bytes with descriptor {:08X} (vtable {:08X}) -> {}: {}", length, descriptor,
              descriptor ? REX_LOAD_U32(descriptor) : 0, int32_t(ctx.r3.u32), head);
}

// sub_82AFFF70(r3 = list loader, r4 = organisation, r5 = first, r6 = count): one page of
// team/<org>/players.
REX_EXTERN(__imp__sub_82AFFF70);
extern "C" REX_FUNC(sub_82AFFF70) {
  if (Tracing())
    REXLOG_INFO("[gmc] players page: loader {:08X} org {} first {} count {} (lr {:08X}, offset field {})",
                ctx.r3.u32, int32_t(ctx.r4.u32), int32_t(ctx.r5.u32), int32_t(ctx.r6.u32), uint32_t(ctx.lr),
                ctx.r3.u32 ? int32_t(REX_LOAD_U32(ctx.r3.u32 + 48)) : 0);
  {
    std::lock_guard<std::mutex> lock(g_org_mu);
    g_asked_org[ctx.r3.u32] = int32_t(ctx.r4.u32);
  }
  __imp__sub_82AFFF70(ctx, base);
}

// sub_82B2C268(r3 = list loader, r4 = reply, r5 = &count, r6 = &organisation): one page's players into the
// league; org is written only from a player.
REX_EXTERN(__imp__sub_82B2C268);
extern "C" REX_FUNC(sub_82B2C268) {
  if (EmptyPageOrgOn() && ctx.r6.u32) {
    std::lock_guard<std::mutex> lock(g_org_mu);
    if (auto it = g_asked_org.find(ctx.r3.u32); it != g_asked_org.end()) REX_STORE_U32(ctx.r6.u32, uint32_t(it->second));
  }
  const uint32_t count_at = ctx.r5.u32, org_at = ctx.r6.u32;
  __imp__sub_82B2C268(ctx, base);
  if (Tracing() && count_at && org_at)
    REXLOG_INFO("[gmc] players page read: {} players, org {}", int32_t(REX_LOAD_U32(count_at)),
                int32_t(REX_LOAD_U32(org_at)));
}

// sub_82B2E6E8: the player list loader's reply handler (r3 = loader + 4).
REX_EXTERN(__imp__sub_82B2E6E8);
extern "C" REX_FUNC(sub_82B2E6E8) {
  const uint32_t self = ctx.r3.u32;
  if (Tracing()) REXLOG_INFO("[gmc] players reply in: loader+4 {:08X} offset {}", self, int32_t(REX_LOAD_U32(self + 44)));
  __imp__sub_82B2E6E8(ctx, base);
  if (Tracing()) REXLOG_INFO("[gmc] players reply out: offset {}", int32_t(REX_LOAD_U32(self + 44)));
}

// sub_82A22028(r3 = league, r4 = state type, r5 = value, r6, r7 = tier): set a league state (a GM
// Connected league sends it to the server, an offline one keeps it).
REX_EXTERN(__imp__sub_82A22028);
extern "C" REX_FUNC(sub_82A22028) {
  if (Tracing())
    REXLOG_INFO("[gmc] state set: type {} value {} r6 {} r7 {} (lr {:08X})", int32_t(ctx.r4.u32), int32_t(ctx.r5.u32),
                int32_t(ctx.r6.u32), int32_t(ctx.r7.u32), uint32_t(ctx.lr));
  __imp__sub_82A22028(ctx, base);
}

// Club 0's money (sub_82B5F478's record, see sub_82B57CC0 below), logged at every traced call that finds it changed.
static void TraceMoney(uint8_t* base, const char* where) {
  static uint32_t last[3] = {};
  const uint32_t logic = REX_LOAD_U32(0x83BDC414);
  if (!Tracing() || logic < 0x40000000) return;
  const uint32_t now[3] = {REX_LOAD_U32(logic), REX_LOAD_U32(logic + 4), REX_LOAD_U32(logic + 8)};
  if (!std::memcmp(now, last, sizeof(now))) return;
  REXLOG_INFO("[gmc] money of club 0 is now: day {}, payroll {}, spent {} (was day {}, {}, {}) seen {} | {}", now[0], now[1],
              now[2], last[0], last[1], last[2], where, nhl::dev::GuestCallers(8));
  std::memcpy(last, now, sizeof(now));
}

// sub_82A243E8(r3 = path, ..., r5 = reply handler, ...): one blocking league request. Logs the
// path and the outcome (false = failed; inside an advance, a failure restores the league).
REX_EXTERN(__imp__sub_82A243E8);
extern "C" REX_FUNC(sub_82A243E8) {
  if (!Tracing()) {
    __imp__sub_82A243E8(ctx, base);
    return;
  }
  std::string path;
  for (uint32_t i = 0, at = ctx.r3.u32; at && i < 200; ++i) {
    const char c = char(REX_LOAD_U8(at + i));
    if (!c) break;
    path += c;
  }
  const uint32_t lr = uint32_t(ctx.lr);
  TraceMoney(base, path.c_str());
  __imp__sub_82A243E8(ctx, base);
  REXLOG_INFO("[gmc] request {} -> {} (lr {:08X})", path, int32_t(ctx.r3.u32), lr);
}

// sub_83111F18: tick processing start / end / restore.
REX_EXTERN(__imp__sub_83111F18);
extern "C" REX_FUNC(sub_83111F18) {
  if (Tracing())
    REXLOG_INFO("[gmc] tickprocessing r3 {:08X} r4 {} r5 {} r6 {} (lr {:08X})", ctx.r3.u32, int32_t(ctx.r4.u32),
                int32_t(ctx.r5.u32), int32_t(ctx.r6.u32), uint32_t(ctx.lr));
  __imp__sub_83111F18(ctx, base);
}

// The advance's "all went well" flag (byte 0x83C18DF0): set by sub_831599A8, cleared by
// sub_831596C8 / sub_8316EA08 (any failure); and its last steps, the GM data (sub_83134520) and
// the states (sub_83114688).
#define GMC_TRACE_ORIGINAL(fn, original, what)                                                    \
  REX_EXTERN(original);                                                                           \
  extern "C" REX_FUNC(fn) {                                                                       \
    const uint32_t lr = uint32_t(ctx.lr);                                                         \
    const std::string chain = Tracing() ? nhl::dev::GuestCallers(8) : std::string();              \
    TraceMoney(base, "before " what);                                                             \
    original(ctx, base);                                                                          \
    TraceMoney(base, "after " what);                                                              \
    if (Tracing())                                                                                \
      REXLOG_INFO("[gmc] " what " -> {} (lr {:08X}) {}", int32_t(ctx.r3.u32), lr, chain);         \
  }
#define GMC_TRACE_CALL(fn, what) GMC_TRACE_ORIGINAL(fn, __imp__##fn, what)
// The same for a function with a 32-team change (tools/codegen/gmc32_gen.py): it calls the changed copy, gmc32_<fn>.
#define GMC_TRACE_CALL32(fn, what) GMC_TRACE_ORIGINAL(fn, gmc32_##fn, what)
GMC_TRACE_CALL(sub_831599A8, "advance flag set")
GMC_TRACE_CALL(sub_831596C8, "advance flag cleared (1)")
GMC_TRACE_CALL32(sub_8316EA08, "advance flag cleared (2)")
GMC_TRACE_CALL(sub_83134520, "advance GM data")
GMC_TRACE_CALL(sub_83114688, "advance states")

// sub_831746E0(r3, r4 = the league's info): one advance. Its end compares the league's date with
// a date made by sub_82E27EC0(out, a, b, c) from r4 +84/+80/+76.
// sub_82AF8BF0: the league calendar (u32 +16 = today, a day number).
static uint32_t g_calendar = 0;
REX_EXTERN(__imp__sub_82AF8BF0);
extern "C" REX_FUNC(sub_82AF8BF0) {
  __imp__sub_82AF8BF0(ctx, base);
  g_calendar = ctx.r3.u32;
}
// (sub_831746E0, the advance itself, is hooked by gmc_fixes.cpp, which calls GmcTraceAdvance.)
void GmcTraceAdvance(uint8_t* base, uint32_t info, bool after) {
  if (!Tracing()) return;
  if (g_calendar) REXLOG_INFO("[gmc] advance: today {} ({})", int32_t(REX_LOAD_U32(g_calendar + 16)), after ? "after" : "before");
  if (!after && info) {
    std::string f;
    for (uint32_t off = 0; off < 112; off += 4) f += fmt::format(" +{}={}", off, int32_t(REX_LOAD_U32(info + off)));
    REXLOG_INFO("[gmc] advance info:{}", f);
  }
}
// (sub_82E27EC0 is hooked by gmc_fixes.cpp.)
GMC_TRACE_CALL(sub_8316F098, "advance step A (settings, schedule)")
GMC_TRACE_CALL(sub_831739E0, "advance step B")
// (sub_83113590, the settings read, is hooked by gmc_period.cpp.)
// Every step of an advance (sub_831746E0 runs each only when the ones before succeeded).
GMC_TRACE_CALL(sub_83135B28, "advance step: team strategies")
GMC_TRACE_CALL(sub_83179868, "advance step 83179868")
GMC_TRACE_CALL(sub_8316EA50, "advance step 8316EA50")
GMC_TRACE_CALL(sub_8316F048, "advance step 8316F048")
GMC_TRACE_CALL(sub_83174458, "advance step 83174458")
GMC_TRACE_CALL(sub_83171070, "advance step 83171070")
GMC_TRACE_CALL(sub_83174250, "advance step 83174250")
GMC_TRACE_CALL32(sub_83171778, "advance step 83171778 (RFA offers)")
GMC_TRACE_CALL32(sub_831726F8, "advance step 831726F8")
// The save of changed players (r3: +40, +44 the list of {player index, ?}, +16 index -> record, +8 the records, 556
// bytes each, +123 the team).
REX_EXTERN(__imp__sub_82A17038);
extern "C" REX_FUNC(sub_82A17038) {
  if (Tracing()) {
    const uint32_t org = ctx.r3.u32, begin = REX_LOAD_U32(org + 40), end = REX_LOAD_U32(org + 44);
    std::string who;
    for (uint32_t at = begin; at < end && at < begin + 8 * 12; at += 8) {
      const uint32_t i = REX_LOAD_U32(at);
      const int16_t row = i < 32768 ? int16_t(REX_LOAD_U16(REX_LOAD_U32(org + 16) + 2 * i)) : int16_t(-1);
      const int team = row < 0 ? -1 : int8_t(REX_LOAD_U8(REX_LOAD_U32(org + 8) + 556u * uint32_t(row) + 123));
      who += fmt::format(" {}@{}", i, team);
    }
    REXLOG_INFO("[gmc] save of {} changed players (team {}):{} | {}", (end - begin) / 8, ctx.r4.s32, who, nhl::dev::GuestCallers(6));
  }
  __imp__sub_82A17038(ctx, base);
}
GMC_TRACE_CALL(sub_83159710, "advance step 83159710")
GMC_TRACE_CALL(sub_8316F7B0, "advance step 8316F7B0")
// The roster clean-up step's parts.
GMC_TRACE_CALL(sub_8316CBB8, "cleanup 8316CBB8")
GMC_TRACE_CALL(sub_8315BB98, "cleanup 8315BB98")
GMC_TRACE_CALL(sub_8316CF68, "cleanup 8316CF68")
GMC_TRACE_CALL(sub_8315BC78, "cleanup 8315BC78")
GMC_TRACE_CALL(sub_8315BE28, "cleanup 8315BE28")
GMC_TRACE_CALL(sub_82AFD518, "cleanup 82AFD518")
GMC_TRACE_CALL32(sub_83159B20, "cleanup 83159B20")
GMC_TRACE_CALL(sub_83172068, "cleanup 83172068")
GMC_TRACE_CALL(sub_8316F958, "cleanup team check A")
GMC_TRACE_CALL(sub_82975100, "cleanup gate 82975100")

// Check B's numbers: the team's cap (sub_82B639C8(salary logic, team)) and a player's cap hit
// (sub_82B580B0(salary logic, player)), logged while check B runs.
static thread_local int g_in_check_b = 0;
REX_EXTERN(__imp__sub_82B639C8);
extern "C" REX_FUNC(sub_82B639C8) {
  const uint32_t team = ctx.r4.u32;
  __imp__sub_82B639C8(ctx, base);
  if (Tracing() && g_in_check_b) REXLOG_INFO("[gmc] cap(team {}) -> {}", int32_t(team), int32_t(ctx.r3.u32));
}
REX_EXTERN(__imp__sub_82B580B0);
extern "C" REX_FUNC(sub_82B580B0) {
  const uint32_t who = ctx.r4.u32;
  __imp__sub_82B580B0(ctx, base);
  if (Tracing() && g_in_check_b && g_in_check_b < 400) {
    ++g_in_check_b;
    REXLOG_INFO("[gmc] salary({:08X}) -> {}", who, int32_t(ctx.r3.u32));
  }
}
REX_EXTERN(__imp__sub_83170368);
extern "C" REX_FUNC(sub_83170368) {
  const uint32_t team = ctx.r4.u32, lr = uint32_t(ctx.lr);
  g_in_check_b = 1;
  __imp__sub_83170368(ctx, base);
  g_in_check_b = 0;
  if (Tracing()) REXLOG_INFO("[gmc] cleanup team check B (team arg {:08X}) -> {} (lr {:08X})", team, int32_t(ctx.r3.u32), lr);
}

// The cap space's parts (sub_82B639C8): the team's salary record (sub_82B5F478 -> +8, +28), two
// salary sums (sub_82B5FDF8, sub_82B5FEB0), the days left (sub_82B58148), the cap (u32 0x83A15328
// + 4, used when byte 0x83A14D82 is set; else 1,000,000,000).
#define GMC_TRACE_B(fn, what)                                                                     \
  REX_EXTERN(__imp__##fn);                                                                        \
  extern "C" REX_FUNC(fn) {                                                                       \
    const uint32_t a4 = ctx.r4.u32;                                                               \
    __imp__##fn(ctx, base);                                                                       \
    if (Tracing() && g_in_check_b) REXLOG_INFO("[gmc] " what "({}) -> {}", int32_t(a4), int32_t(ctx.r3.u32)); \
  }
GMC_TRACE_B(sub_82B5FDF8, "salary sum A")
GMC_TRACE_B(sub_82B5FEB0, "salary sum B")
GMC_TRACE_B(sub_82B58148, "days left")
// gmc32_sub_82B5F478: the game's, with the 32-team change (tools/codegen/gmc32_gen.py).
REX_EXTERN(gmc32_sub_82B5F478);
extern "C" REX_FUNC(sub_82B5F478) {
  gmc32_sub_82B5F478(ctx, base);
  if (Tracing() && g_in_check_b && ctx.r3.u32) {
    std::string f;
    for (uint32_t off = 0; off < 48; off += 4) f += fmt::format(" +{}={}", off, int32_t(REX_LOAD_U32(ctx.r3.u32 + off)));
    REXLOG_INFO("[gmc] team salary record:{} | cap {} flag {} use-flag {}", f, int32_t(REX_LOAD_U32(0x83A15328 + 4)),
                int(REX_LOAD_U8(0x83A14D82)), int(REX_LOAD_U8(0x83BDC29D)));
  }
}

// The game simulation's weighted pick (sub_82A57778(r3 = weights, r4 = count, r5 = total)): a
// total of 0 divides by zero (a trap, or a random draw that never ends). Logged with the
// weights; the weight of a player is sub_82983458(r3 = the player's sim record, r4 = stat).
REX_EXTERN(__imp__sub_82983458);
static thread_local int g_weight_logs = 0;
extern "C" REX_FUNC(sub_82983458) {
  const uint32_t rec = ctx.r3.u32, stat = ctx.r4.u32, now = ctx.r5.u32;
  __imp__sub_82983458(ctx, base);
  if (Tracing() && int32_t(ctx.r3.u32) <= 0 && g_weight_logs < 60) {
    ++g_weight_logs;
    std::string f;
    for (uint32_t off = 0; off < 64; off += 4) f += fmt::format(" {}", int32_t(REX_LOAD_U32(rec + off)));
    REXLOG_INFO("[gmc] sim weight 0: rec {:08X} stat {} now {} pos {} +36 {} raw {} | {}", rec, stat, int32_t(now),
                int32_t(REX_LOAD_U32(rec + 16)), int32_t(REX_LOAD_U32(rec + 36)),
                int32_t(REX_LOAD_U32(rec + (stat + 31) * 8)), f);
  }
}

// sub_82989A78(r3 = the simulated game): picks the next puck carrier among the attacking team's
// players on the ice (u32 +18092 the team, +(4509 + team) * 4 how many, +(4491 + team * 6 + i) * 4
// their sim records; a record's +16 is its player). It picks again until it gets someone else:
// with one skater on the ice it never ends.
REX_EXTERN(__imp__sub_82989A78);
static int g_pick_logs = 0;
extern "C" REX_FUNC(sub_82989A78) {
  const uint32_t sim = ctx.r3.u32;
  if (Tracing() && g_pick_logs < 40) {
    for (uint32_t team = 0; team < 2; ++team) {
      const int32_t n = int32_t(REX_LOAD_U32(sim + (4509 + team) * 4));
      if (n >= 3) continue;
      ++g_pick_logs;
      std::string ids;
      for (int32_t i = 0; i < 6; ++i) {
        const uint32_t rec = REX_LOAD_U32(sim + (4491 + team * 6 + i) * 4);
        ids += fmt::format(" {}", rec ? int32_t(REX_LOAD_U32(rec + 16)) : -9);
      }
      REXLOG_INFO("[gmc] sim: team side {} has {} on the ice (attacking side {}):{}", team, n,
                  int32_t(REX_LOAD_U32(sim + 18092)), ids);
    }
  }
  __imp__sub_82989A78(ctx, base);
}

// sub_8298A438(r3 = the simulated game): draws a position and looks for it among a side's
// players on the ice (record +16 = position), again and again until it finds one.
// (sub_8298A438 is hooked by gmc_fixes.cpp, which calls GmcTracePositions.)
static int g_pos_logs = 0;
void GmcTracePositions(uint8_t* base, uint32_t sim) {
  if (Tracing() && g_pos_logs < 300) {
    std::string s;
    bool odd = false;
    for (uint32_t team = 0; team < 2; ++team) {
      const int32_t n = int32_t(REX_LOAD_U32(sim + (4509 + team) * 4));
      s += fmt::format(" | side {} n={}:", team, n);
      uint32_t seen = 0;
      for (int32_t i = 0; i < 6; ++i) {
        const uint32_t rec = REX_LOAD_U32(sim + (4491 + team * 6 + i) * 4);
        const int32_t pos = rec ? int32_t(REX_LOAD_U32(rec + 16)) : -9;
        if (i < n && pos >= 0 && pos < 32) seen |= 1u << pos;
        s += fmt::format(" {}", pos);
      }
      odd |= n < 5 || (seen & 0x1F) != 0x1F;
    }
    if (odd) {
      ++g_pos_logs;
      REXLOG_INFO("[gmc] sim positions (odd){} | +18036 {} {} +18260 {} {}", s, int32_t(REX_LOAD_U32(sim + 18036)),
                  int32_t(REX_LOAD_U32(sim + 18040)), int32_t(REX_LOAD_U32(sim + 18260)), int32_t(REX_LOAD_U32(sim + 18264)));
    }
  }
}

// GM Connected's popups (sub_831AF0F0(r3, r4 = which)): who asked for one.
REX_EXTERN(__imp__sub_831AF0F0);
extern "C" REX_FUNC(sub_831AF0F0) {
  if (Tracing())
    REXLOG_INFO("[gmc] popup {} (lr {:08X}) {}", int32_t(ctx.r3.u32), uint32_t(ctx.lr), nhl::dev::GuestCallers(10));
  __imp__sub_831AF0F0(ctx, base);
}

// The roster check before a GM's game (sub_831A3360(r3, r4 = team) -> valid): 18+ healthy
// skaters (sub_82B93E88 - sub_82B94050), 2+ healthy goalies (sub_82B93EE8 - sub_82B940B0), no
// problem (sub_82B5F9B0 = 0) and a lines state (sub_82B7D9E8) of 5 or 6.
#define GMC_TRACE_ROSTER(fn, what)                                                                \
  REX_EXTERN(__imp__##fn);                                                                        \
  extern "C" REX_FUNC(fn) {                                                                       \
    const uint32_t lr = uint32_t(ctx.lr);                                                         \
    __imp__##fn(ctx, base);                                                                       \
    if (Tracing() && lr > 0x831A3360 && lr < 0x831A3480)                                          \
      REXLOG_INFO("[gmc] roster check: " what " -> {}", int32_t(ctx.r3.u32));                     \
  }
GMC_TRACE_ROSTER(sub_82B93E88, "skaters")
GMC_TRACE_ROSTER(sub_82B94050, "skaters out")
GMC_TRACE_ROSTER(sub_82B93EE8, "goalies")
GMC_TRACE_ROSTER(sub_82B940B0, "goalies out")
GMC_TRACE_ROSTER(sub_82B5F9B0, "problem")
GMC_TRACE_ROSTER(sub_82B7D9E8, "lines state")

// The lines' slots (sub_82B7CE50(r3 = lines): 21 groups of up to 5 roster indices at +4, the group
// sizes at 0x82087658; an index of 40 or more is an empty slot and the lines are invalid).
REX_EXTERN(__imp__sub_82B7CE50);
extern "C" REX_FUNC(sub_82B7CE50) {
  const uint32_t lines = ctx.r3.u32;
  __imp__sub_82B7CE50(ctx, base);
  if (!Tracing() || !ctx.r3.u32) return;
  std::string out;
  for (uint32_t g = 0; g < 21; ++g) {
    const uint32_t n = REX_LOAD_U32(0x82087658 + g * 4);
    out += " [";
    for (uint32_t i = 0; i < n; ++i) out += std::to_string(int32_t(REX_LOAD_U32(lines + 4 + (g * 5 + i) * 4))) + (i + 1 < n ? "," : "");
    out += "]";
  }
  REXLOG_INFO("[gmc] lines invalid:{}", out);
  const uint32_t team = REX_LOAD_U32(REX_LOAD_U32(lines + 424) + 12);
  const int32_t count = int32_t(REX_LOAD_U32(team + 3424));
  for (int32_t i = 0; i < count && i < 40; ++i) {
    std::string bytes;
    for (uint32_t o = 404; o < 490; ++o) {
      const uint8_t v = REX_LOAD_U8(team + i * 71 + o);
      bytes += v ? char('0' + (v < 10 ? v : 9)) : '.';
    }
    REXLOG_INFO("[gmc]   player {} status {} rec {}", i, int32_t(REX_LOAD_U32(team + 104 + i * 4)), bytes);
  }
}

// sub_82B7D790(r3 = lines): true when a line player cannot play (lines state 3): a skater slot's
// player is not a skater (+121 position 0..3), is hurt (sub_82B54290: the 16 bytes at +448) or is
// not dressed (team +104 + 4i). Logs each slot's player when it is true.
REX_EXTERN(__imp__sub_82B7D790);
extern "C" REX_FUNC(sub_82B7D790) {
  const uint32_t lines = ctx.r3.u32;
  __imp__sub_82B7D790(ctx, base);
  if (!Tracing() || !(ctx.r3.u32 & 0xFF) || !lines) return;
  const uint32_t team = REX_LOAD_U32(REX_LOAD_U32(lines + 424) + 12);
  for (uint32_t g = 0; g < 21; ++g) {
    const uint32_t n = REX_LOAD_U32(0x82087658 + g * 4);
    std::string out;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t idx = REX_LOAD_U32(lines + 4 + (g * 5 + i) * 4);
      if (idx >= 40) { out += " -"; continue; }
      const uint32_t rec = REX_LOAD_U32(team + (idx + 816) * 4);
      std::string hurt;
      for (uint32_t o = 448; o < 464 && rec; ++o) hurt += std::to_string(REX_LOAD_U8(rec + o)) + ".";
      out += " " + std::to_string(idx) + "(pos " + std::to_string(rec ? REX_LOAD_U8(rec + 121) : 99) + " st " +
             std::to_string(int32_t(REX_LOAD_U32(team + 104 + idx * 4))) + " inj " + hurt + ")";
    }
    REXLOG_INFO("[gmc] lines unfit group {}:{}", g, out);
  }
}

void GmcLogFailureCallback(uint8_t* base, const char* name, uint32_t self, uint32_t lr) {
  REXLOG_WARN("[gmc] {} (connection error shown): this {:08X} vtable {:08X} lr {:08X} {}", name, self,
              self ? REX_LOAD_U32(self) : 0, lr, nhl::dev::GuestCallers(12));
}

// A club's money this season: the record (sub_82B5F478(salary logic, club), 332 bytes a club: +0 the day it is booked up
// to, +4 its payroll, +8 spent so far) is brought up to a day by sub_82B57CC0(r4 = record, r5 -> day).
// The first two clubs' are logged.
REX_EXTERN(__imp__sub_82B57CC0);
extern "C" REX_FUNC(sub_82B57CC0) {
  const uint32_t record = ctx.r4.u32, day = REX_LOAD_U32(ctx.r5.u32), logic = REX_LOAD_U32(0x83BDC414);
  const uint32_t from = REX_LOAD_U32(record), spent = REX_LOAD_U32(record + 8);
  __imp__sub_82B57CC0(ctx, base);
  if (Tracing() && day != from && record - logic < 2 * 332)
    REXLOG_INFO("[gmc] money of club {}: day {} to {}, payroll {}, spent {} to {} | {}", (record - logic) / 332, from, day,
                REX_LOAD_U32(record + 4), spent, REX_LOAD_U32(record + 8), nhl::dev::GuestCallers(6));
}
