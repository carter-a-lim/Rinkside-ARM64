// GM Connected: schedule periods longer than two weeks (documentation/online/gm-connected.md, 1.8a).
//
// "Schedule Period Length" (league setting gametimeticklength) is a number into the days table {3, 7, 14} at
// 0x8216BF04. An advance ends in sub_8316F098(r3 = the key dates, r4 = the league's info), which reads the settings
// (sub_83113590), refuses a number of 3 or more, and makes the next period: day by day from the end of the last one
// until that many days are in it or one of the league's key dates (the draft, the trade deadline, the season's start
// and end, ...) is reached. Playoff periods are a round each, whatever the setting.
//
// Three choices are added behind the game's own: 4 weeks, half a season and to the season's end. For them the settings
// read answers "2" with the table's third entry set to the choice's days, so the game's own loop makes the period. Half
// a season and to the season's end also pass the key dates in the middle of the season, which cut every period there;
// those outside it (the summer's, the season's start and its end) always end one. The summer keeps the game's two weeks
// with all three: the clubs sign the players they lost on 1 July a few with every advance. After one advance of 61 days
// some had 11 left, too few for a simulated game (a side with nobody on the ice).
//
// The setting itself is stored on the league service as 3, 4 or 5. A commissioner needs a game with this file to
// advance such a league; an older one fails the advance, which leaves the league as it was.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include "shared/app/macos/guest_pages.h"
#endif

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/gm-connected/gmc_period.h"
#include "shared/runtime/guest_memory.h"

namespace {
constexpr uint32_t kSettingRow = 0x82052910;  // id, label, type, lowest, highest, default, count, labels
constexpr uint32_t kSettingId = 247;
constexpr uint32_t kDays = 0x8216BF04;           // 3, 7, 14
constexpr uint32_t kSummaryLabels = 0x83A8E84C;  // the same three labels, of the league's page (sub_831A7560)
constexpr uint32_t kCalendar = 0x83BDC000;       // -> the league's calendar: u32 +16 today
constexpr uint32_t kStock = 3, kLast = 2;        // the game's own choices, the last of them
constexpr int32_t kMaxRounds = 14;               // of the computer clubs' moves in an advance
constexpr uint32_t kResultDays = 28;             // of past games on the hub, with the longer periods
constexpr uint32_t kTaskTag = 0x82092700;       // "SequencedTask", the name of such an allocation
constexpr uint32_t kMoneyRead = 0x83134548;      // where sub_83134520 reads the GMs' records
constexpr uint32_t kGmBytes = 452;               // one of them: +0 club, +112 spent, +444 games, +448 payroll sum
constexpr uint32_t kSalaryLogic = 0x83BDC414;    // -> the clubs' salary records
constexpr uint32_t kSalaryReady = 0x83BDC29D;    // u8, they are made
constexpr uint32_t kOwnRange = 28;               // days the game asks for rightly itself
constexpr uint32_t kGamesRequest = 0x82BF2AC4;   // where the list of games (sub_82BF2570) asks the league service
constexpr uint32_t kTradeDeadline = 5, kSigningDeadline = 15;  // the kinds of key date that cut a season (2 March, 30 November)
constexpr uint32_t kSeasonEnd = 16;                            // the last day of the regular season

struct Choice {
  const char* key;    // of its text: a text database may have it, else
  const char* label;  // the English one
  uint32_t days;
  bool past_dates;  // the key dates within the season do not end the period
};
constexpr Choice kAdded[] = {{"TXT_RS_PERIOD_4_WEEKS", "4 Weeks", 28, false},
                                {"TXT_RS_PERIOD_HALF_SEASON", "Half Season", 92, true},
                                {"TXT_RS_PERIOD_SEASON_END", "To Season End", 400, true}};
constexpr uint32_t kCount = kStock + uint32_t(std::size(kAdded));

uint32_t g_labels = 0;      // kCount text pointers
uint32_t g_dates = 0;       // the key dates a long period keeps: begin, end, then the dates
constexpr uint32_t kMaxDates = 64;
uint32_t g_games_end = 0;   // the day the list of an advance's games ends before, while it is read
int32_t g_played = 0;       // days in the period the running advance has just played

// The table and the setting's row are in the image's read-only data.
bool StoreImage(uint8_t* base, uint32_t va, uint32_t value) {
  uint8_t* p = base + va;
#ifdef __APPLE__
  const uint32_t word = std::byteswap(value);
  if (nhl::mac::WriteData(p, &word, sizeof(word))) return true;
  REXLOG_WARN("[gmc] period: cannot update setting at {:08X}", va);
  return false;
#else
#ifdef _WIN32
  DWORD old = 0;
  const bool changed = VirtualProtect(p, 4, PAGE_READWRITE, &old) != 0;
#endif
  nhl::guest::StoreBE32(p, value);
#ifdef _WIN32
  if (changed) VirtualProtect(p, 4, old, &old);
#endif
  return true;
#endif
}

const Choice* Added(uint32_t setting) {
  return g_labels && setting >= kStock && setting < kCount ? &kAdded[setting - kStock] : nullptr;
}

int32_t DayNumber(PPCContext& ctx, uint8_t* base, uint32_t year, uint32_t month, uint32_t day) {
  PPCContext call = ctx;
  call.r1.u32 -= 256;
  const uint32_t out = call.r1.u32 + 128;
  call.r3.u64 = out;
  call.r4.u64 = year;
  call.r5.u64 = month;
  call.r6.u64 = day;
  call.lr = 0;
  sub_82E27EC0(call, base);
  return int32_t(REX_LOAD_U32(out));
}

// The key dates (day number, kind) without the two in the middle of the season. 0: as the game has them.
uint32_t DatesOutsideSeason(uint8_t* base, uint32_t list) {
  const uint32_t begin = REX_LOAD_U32(list), end = REX_LOAD_U32(list + 4);
  if (!begin || end <= begin || (end - begin) / 8 > kMaxDates) return 0;
  if (!g_dates) g_dates = nhl::guest::GuestAlloc(8 + 8 * kMaxDates);
  if (!g_dates) return 0;
  uint32_t to = g_dates + 8;
  for (uint32_t at = begin; at < end; at += 8) {
    const uint32_t day = REX_LOAD_U32(at), kind = REX_LOAD_U32(at + 4);
    REXLOG_DEBUG("[gmc] period: key date {} on day {}", kind, day);
    if (kind == kTradeDeadline || kind == kSigningDeadline) continue;
    REX_STORE_U32(to, day);
    REX_STORE_U32(to + 4, kind);
    to += 8;
  }
  REX_STORE_U32(g_dates, g_dates + 8);
  REX_STORE_U32(g_dates + 4, to);
  return g_dates;
}

// Whether a period that starts on day $first is in the regular season: the next key date is one of the season's three.
bool InSeason(uint8_t* base, uint32_t list, int32_t first) {
  const uint32_t begin = REX_LOAD_U32(list), end = REX_LOAD_U32(list + 4);
  if (!begin || end <= begin || (end - begin) / 8 > kMaxDates) return false;
  int32_t next = INT32_MAX;
  uint32_t kind = 0;
  for (uint32_t at = begin; at < end; at += 8) {
    const int32_t day = int32_t(REX_LOAD_U32(at));
    if (day >= first && day < next) next = day, kind = REX_LOAD_U32(at + 4);
  }
  return kind == kSigningDeadline || kind == kTradeDeadline || kind == kSeasonEnd;
}
}  // namespace

namespace nhl::online {

void AddGmcPeriods(uint8_t* base) {
  const uint32_t labels = REX_LOAD_U32(kSettingRow + 28);
  if (REX_LOAD_U32(kSettingRow) != kSettingId || REX_LOAD_U32(kSettingRow + 24) != kStock ||
      REX_LOAD_U32(kDays) != 3 || REX_LOAD_U32(kDays + 4) != 7 || REX_LOAD_U32(kDays + 8) != 14) {
    REXLOG_WARN("[gmc] period: the length setting is not where it was: no longer periods");
    return;
  }
  const uint32_t list = nhl::guest::GuestAlloc(4 * kCount + 32 * uint32_t(std::size(kAdded)));
  if (!list) return;
  for (uint32_t i = 0; i < kStock; ++i) REX_STORE_U32(list + 4 * i, REX_LOAD_U32(labels + 4 * i));
  for (uint32_t i = kStock; i < kCount; ++i) {
    const uint32_t text = list + 4 * kCount + 32 * (i - kStock);
    std::strncpy(reinterpret_cast<char*>(base + text), kAdded[i - kStock].key, 31);
    REX_STORE_U32(list + 4 * i, text);
  }
  if (!StoreImage(base, kSettingRow + 28, list) ||
      !StoreImage(base, kSettingRow + 24, kCount) ||
      !StoreImage(base, kSettingRow + 16, kCount - 1)) return;
  g_labels = list;
  REXLOG_INFO("[gmc] period: {} lengths to choose from", kCount);
}

}  // namespace nhl::online

// The league's settings, read into r5 (+8 = the period's length). The caller at 0x8316F0E0 is the end of an advance
// (sub_8316F098: r29 = the key dates, r31 = the league's info with the period just played at +76..+96).
REX_EXTERN(__imp__sub_83113590);
extern "C" REX_FUNC(sub_83113590) {
  const uint32_t settings = ctx.r5.u32, lr = uint32_t(ctx.lr);
  __imp__sub_83113590(ctx, base);
  if (lr != 0x8316F0E0 || !ctx.r3.u8) return;
  const uint32_t info = ctx.r31.u32;
  const auto day = [&](uint32_t at) {
    return DayNumber(ctx, base, REX_LOAD_U32(info + at + 8), REX_LOAD_U32(info + at + 4), REX_LOAD_U32(info + at));
  };
  const int32_t last = day(88);
  g_played = last - day(76) + 1;
  const uint32_t setting = REX_LOAD_U32(settings + 8);
  const Choice* choice = Added(setting);
  const bool in_season = InSeason(base, ctx.r29.u32, last + 1);
  if (!StoreImage(base, kDays + 4 * kLast, choice && in_season ? choice->days : 14)) return;
  if (!choice) return;
  REX_STORE_U32(settings + 8, kLast);
  uint32_t dates = 0;
  if (in_season && choice->past_dates && (dates = DatesOutsideSeason(base, ctx.r29.u32))) ctx.r29.u64 = dates;
  const uint32_t calendar = REX_LOAD_U32(kCalendar);
  REXLOG_INFO("[gmc] period: the next one is \"{}\" (day {}, {} days played{})", in_season ? choice->label : "2 Weeks, out of season",
              calendar ? int32_t(REX_LOAD_U32(calendar + 16)) : -1, g_played,
              dates ? ", past the season's key dates" : "");
}

// The clubs' money on the league service: sub_83134520(r5 = days) reads the GMs' records (sub_83131000) and adds payroll *
// days / season days to what each club has spent, in 32 bits. From 61 days on the product no longer fits (69,765,000 * 197
// was booked as 4,359,406): the clubs seemed to have paid next to nothing, the lowest payroll could not be reached any
// more and the next advance failed. What the game's sum will be short of is added to the records first.
REX_EXTERN(__imp__sub_83131000);
REX_EXTERN(__imp__sub_82B4F168);
REX_EXTERN(__imp__sub_82B5FC00);
extern "C" REX_FUNC(sub_83131000) {
  const uint32_t lr = uint32_t(ctx.lr);
  __imp__sub_83131000(ctx, base);
  const int32_t days = ctx.r29.s32;
  if (lr != kMoneyRead || !(ctx.r3.u32 & 0xFF) || days <= 14) return;
  const uint32_t begin = REX_LOAD_U32(ctx.r30.u32), end = REX_LOAD_U32(ctx.r30.u32 + 4);
  const uint32_t logic = REX_LOAD_U32(kSalaryLogic);
  if (!logic || !REX_LOAD_U8(kSalaryReady)) return;
  PPCContext call = ctx;
  __imp__sub_82B4F168(call, base);
  const uint32_t season = call.r3.u32;
  if (!season) return;
  uint32_t clubs = 0;
  for (uint32_t at = begin; at + kGmBytes <= end; at += kGmBytes) {
    const uint32_t games = REX_LOAD_U32(at + 444);
    uint32_t payroll = 0;
    if (games) {
      payroll = REX_LOAD_U32(at + 448) / games;
    } else {
      call = ctx;
      call.r3.u64 = logic;
      call.r4.u64 = REX_LOAD_U32(at);
      __imp__sub_82B5FC00(call, base);
      payroll = call.r3.u32;
    }
    const uint32_t right = uint32_t(uint64_t(payroll) * uint32_t(days) / season);
    const uint32_t wrapped = payroll * uint32_t(days) / season;
    if (right == wrapped) continue;
    REX_STORE_U32(at + 112, REX_LOAD_U32(at + 112) + right - wrapped);
    ++clubs;
  }
  REXLOG_INFO("[gmc] period: {} days of payroll booked, {} clubs' past 32 bits", days, clubs);
}

// The computer clubs' trades and signings at the end of an advance (sub_831723B8, r4 = the setting's days): that many
// rounds, one after the other on the same day. The game's most is 14; 92 of them took 100 s.
REX_EXTERN(__imp__sub_831723B8);
extern "C" REX_FUNC(sub_831723B8) {
  if (ctx.r4.s32 > kMaxRounds) ctx.r4.s64 = kMaxRounds;
  __imp__sub_831723B8(ctx, base);
}

// The league's page prints the setting (r3 +536) from three labels.
REX_EXTERN(__imp__sub_831A7560);
extern "C" REX_FUNC(sub_831A7560) {
  const uint32_t setting = ctx.r3.u32 + 536;
  const uint32_t value = REX_LOAD_U32(setting);
  if (!Added(value)) return __imp__sub_831A7560(ctx, base);
  constexpr uint32_t kLabel = kSummaryLabels + 4 * kLast;
  const uint32_t label = REX_LOAD_U32(kLabel);
  REX_STORE_U32(kLabel, REX_LOAD_U32(g_labels + 4 * value));
  REX_STORE_U32(setting, kLast);
  __imp__sub_831A7560(ctx, base);
  REX_STORE_U32(setting, value);
  REX_STORE_U32(kLabel, label);
}

// The hub asks for the games of the last period (a data source's request 12: r5 +4 = the first day, +8 the last, the day
// before the current period). It takes the setting's days from a table of its own ({3, 7, 14} at 0x82174C9C) without a
// check: a number past it gave a first day centuries away and the hub never came up. r31 +3580 is the setting.
REX_EXTERN(__imp__sub_82C3EBA8);
extern "C" REX_FUNC(sub_82C3EBA8) {
  if (uint32_t(ctx.lr) == 0x831C1308 && ctx.r4.u32 == 12 && Added(REX_LOAD_U32(ctx.r31.u32 + 3580)))
    REX_STORE_U32(ctx.r5.u32 + 4, REX_LOAD_U32(ctx.r5.u32 + 8) + 1 - kResultDays);
  __imp__sub_82C3EBA8(ctx, base);
}

// The task that plays an advance's games (r5 -> the first day, r6 -> the day after the last) asks the league service for
// them by first day, first month and last day: the last month is the same one or the next. Longer periods lost every
// game after that, so the request (sub_83114DC8, r4 = the range: +36 last day, +40 its month, +44 its year, days and
// months from 0) gets the real end. Only for those: when the year turns the game asks for the same days a year ago, which
// has no games, and with the real end it played the whole last season once more over the new one.
REX_EXTERN(__imp__sub_82A26050);
extern "C" REX_FUNC(sub_82A26050) {
  const uint32_t first = REX_LOAD_U32(ctx.r5.u32), end = REX_LOAD_U32(ctx.r6.u32);
  g_games_end = end > first + kOwnRange ? end : 0;
  __imp__sub_82A26050(ctx, base);
  g_games_end = 0;
}

REX_EXTERN(__imp__sub_83114DC8);
extern "C" REX_FUNC(sub_83114DC8) {
  if (g_games_end && uint32_t(ctx.lr) == kGamesRequest) {
    using namespace std::chrono;
    const year_month_day end{sys_days{year{1900} / 1 / 1} + days{g_games_end}};
    const uint32_t range = ctx.r4.u32;
    REX_STORE_U32(range + 36, unsigned(end.day()) - 1);
    REX_STORE_U32(range + 40, unsigned(end.month()) - 1);
    REX_STORE_U32(range + 44, uint32_t(int(end.year())));
  }
  __imp__sub_83114DC8(ctx, base);
}

// Adds a task (r4) to a day's list of them (r3: +8 the tasks, +12 their number, +16 the room, +20 the next to run). The
// list of an advance has room for 64 and the game does not check it.
REX_EXTERN(__imp__sub_82BE3898);
extern "C" REX_FUNC(sub_82BE3898) {
  const uint32_t list = ctx.r3.u32, count = REX_LOAD_U32(list + 12), room = REX_LOAD_U32(list + 16);
  if (room && count >= room) {
    const uint32_t old = REX_LOAD_U32(list + 8);
    PPCContext call = ctx;
    call.r1.u32 -= 256;
    call.lr = 0;
    call.r3.u64 = 8 * room;
    call.r4.u64 = 9;
    call.r5.u64 = kTaskTag;
    call.r6.u64 = 0;
    call.r7.u64 = 16;
    call.r8.u64 = 0;
    sub_82E53E80(call, base);
    const uint32_t bigger = call.r3.u32;
    if (bigger) {
      std::memset(base + bigger, 0, 8 * room);
      std::memcpy(base + bigger, base + old, 4 * room);
      REX_STORE_U32(list + 8, bigger);
      REX_STORE_U32(list + 16, 2 * room);
      call = ctx;
      call.r1.u32 -= 256;
      call.lr = 0;
      call.r3.u64 = old;
      sub_828A3478(call, base);
      REXLOG_INFO("[gmc] period: a day's list of {} tasks was full, now {}", room, 2 * room);
    }
  }
  __imp__sub_82BE3898(ctx, base);
}

// The game's text lookup (r4 = the text's room, r5 = its key, r6 = the room's size): r3 = 0 and an empty text for a key
// its databases do not have.
REX_EXTERN(__imp__sub_8296B2A8);
extern "C" REX_FUNC(sub_8296B2A8) {
  constexpr char kPrefix[] = "TXT_RS_PERIOD_";
  const uint32_t out = ctx.r4.u32, key = ctx.r5.u32, size = ctx.r6.u32;
  __imp__sub_8296B2A8(ctx, base);
  if (ctx.r3.u8 || !out || !key || !size || std::strncmp(reinterpret_cast<const char*>(base + key), kPrefix, sizeof kPrefix - 1))
    return;
  for (const Choice& c : kAdded) {
    if (std::strcmp(reinterpret_cast<const char*>(base + key), c.key)) continue;
    const size_t n = std::min<size_t>(std::strlen(c.label), size - 1);
    std::memcpy(base + out, c.label, n);
    base[out + n] = 0;
    ctx.r3.u64 = 1;
    return;
  }
}
