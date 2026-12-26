// HUT: an online game's Game Awards screen shows what the club is paid. The servers pay an online
// game its Game Awards total x hut-config.yml Values[1] % (200: ZamboniUltimateTeam's online
// multiplier); the screen works its lines out itself from getConfig's award rates, so without this
// it showed the offline amount. Here every award rate the screen reads is scaled for an online game,
// so each line, the total and the playGame CRED it sends are the real amount (the servers pay an
// online CRED as sent, docs/servers/zamboni-hut.md).
//
// - The percent: getConfig's CFGL slot 1 (the servers send Values[1] there; 0 from an older server:
//   nothing is scaled). The game keeps CFGL as an array of 64-bit ints, slot i at +8i, in the
//   object sub_82FEB640 reads it from (u32[0x83BFDB70], vcall +4, then vcall +488 on what that gives).
// - Online: latched at each HUT game's start, matchRegisterStart (CardHouse 1000, RPC stub
//   sub_82FA7F80), from the Blaze game this console is in (OSDK_gameMode 6, HUT;
//   online/client/match/match_rules.h OnlineGameMode). An offline game (no Blaze game) clears it.
// - The rates: sub_82FDFC50(manager, award, field) reads award 0..11's rate (field 0) or cap
//   (field 1) from the table sub_82FEB640 / sub_82FEAA28 fill at getConfig. Field 0 is scaled.
//   The Fan Appreciation base (CFGL 138) is not a rate here and stays as sent.
//
// AFK: an offline game (Single Player) nobody played pays nothing. Without this, starting games and
// leaving the controller paid the Completion Award each time. Three signs, any is enough:
// - The user's team tried fewer than kMinPlays passes and shots together. AI teammates give the puck
//   to the user's skater and never pass or shoot for him, so an AFK team has 0 of both
//   (measured; its hits are not 0: the AI checks). Goals don't matter: a scoreless game pays.
// - Fewer than kMinActions controller actions. With a position locked (goalie above all) the AI does
//   play for the team, so its stats look normal.
// - Half of the controller's runs of ten actions come again with the same timing: a looped macro
//   (pad_activity Repeated). One that moves at random is not caught: whether the stick follows the puck
//   was tried (2026-12-25) and could not tell it from a careless player.
// Then every rate and the Fan Appreciation base are 0 while the total is worked out (sub_82FEB190):
// the Game Awards screen shows 0 coins and playGame's CRED is 0, which the servers pay as sent.
//
// Daily limit: the servers pay offline games at most hut-config.yml OfflineCoinsPerDay a UTC day, while
// the screen shows the game's own total. CFGL slot 2 is what the day has left, plus 1 (0: no limit or an
// older server); a game over it gets a notice. The servers alone decide what is paid.
#include <atomic>
#include <cstdint>
#include <ctime>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "online/client/match/match_rules.h"
#include "online/client/social/chat.h"
#include "shared/input/pad_activity.h"

namespace {
constexpr uint32_t kConfigOwner = 0x83BFDB70;
constexpr uint32_t kPercentSlot = 1;
constexpr uint32_t kLeftSlot = 2;
constexpr int kHutMode = 6;

std::atomic<int> g_percent{100};
std::atomic<bool> g_online{false};
std::atomic<int64_t> g_left{-1};  // coins offline games can still pay on day g_left_day; -1: not known
std::atomic<int64_t> g_left_day{0};
int64_t Day() { return static_cast<int64_t>(std::time(nullptr)) / 86400; }

// Offline games only: see "AFK" above.
constexpr uint32_t kTeamStats = 0x83C1D120;  // -> both teams' stats, home then away: int16 by stat number
constexpr uint32_t kTeamStatsSize = 1876;
constexpr uint32_t kStatShots = 15, kStatPassAttempts = 28;
constexpr uint32_t kFanSlot = 138;
constexpr int kMinPlays = 5;          // passes tried + shots, the user's team
constexpr uint32_t kMinActions = 30;  // pad_activity: a press or push unlike the one before
constexpr float kMaxRepeated = 0.5f;  // pad_activity Repeated: a loop's share is near 1
std::atomic<bool> g_offline{false};
std::atomic<uint32_t> g_actions_at_start{0};
thread_local bool t_no_coins = false;  // while an AFK game's total is worked out: every rate is 0

uint32_t VirtualCall(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t offset) {
  if (!object || !REX_LOAD_U32(object)) return 0;
  const uint32_t fn = REX_LOAD_U32(REX_LOAD_U32(object) + offset);
  if (!fn) return 0;
  PPCContext c = ctx;
  c.r3.u64 = object;
  {
    PPCContext& ctx = c;  // REX_CALL_INDIRECT_FUNC calls with `ctx`
    REX_CALL_INDIRECT_FUNC(fn);
  }
  return c.r3.u32;
}

// getConfig's CFGL as the game keeps it: 64-bit ints, slot i at +8i.
uint32_t Config(PPCContext& ctx, uint8_t* base) {
  const uint32_t owner = REX_LOAD_U32(kConfigOwner);
  const uint32_t first = owner ? VirtualCall(ctx, base, owner, 4) : 0;
  return first ? VirtualCall(ctx, base, first, 488) : 0;
}
}  // namespace

REX_EXTERN(__imp__sub_82FEB640);
REX_EXTERN(__imp__sub_82FA7F80);
REX_EXTERN(__imp__sub_82FDFC50);
REX_EXTERN(__imp__sub_82FEB190);

// getConfig's award table: also the online percent from CFGL slot 1.
extern "C" REX_FUNC(sub_82FEB640) {
  if (const uint32_t config = Config(ctx, base)) {
    const int64_t sent = static_cast<int64_t>(REX_LOAD_U64(config + 8 * kPercentSlot));
    const int percent = sent > 0 && sent <= 1000 ? static_cast<int>(sent) : 100;
    if (g_percent.exchange(percent) != percent)
      REXLOG_INFO("[hut-coins] online games pay {}% of their Game Awards (CFGL slot {})", percent, kPercentSlot);
    const int64_t left = static_cast<int64_t>(REX_LOAD_U64(config + 8 * kLeftSlot)) - 1;
    g_left_day = Day();
    if (g_left.exchange(left) != left) REXLOG_INFO("[hut-coins] offline games can still pay {} coins today", left);
  }
  __imp__sub_82FEB640(ctx, base);
}

// matchRegisterStart: online or not, for this game's Game Awards.
extern "C" REX_FUNC(sub_82FA7F80) {
  const bool online = nhl::online::OnlineGameMode() == kHutMode;
  if (g_online.exchange(online) != online || online)
    REXLOG_INFO("[hut-coins] HUT game start: {}", online ? "online" : "offline");
  g_offline = nhl::online::OnlineGameMode() < 0;  // -1: in no online game
  g_actions_at_start = nhl::pad_activity::Count();
  __imp__sub_82FA7F80(ctx, base);
}

// An award's rate or cap; an online game's rates are scaled.
extern "C" REX_FUNC(sub_82FDFC50) {
  const uint32_t field = ctx.r5.u32;
  __imp__sub_82FDFC50(ctx, base);
  if (t_no_coins && field == 0) {
    ctx.r3.u64 = 0;
    return;
  }
  const int percent = g_percent.load();
  if (field != 0 || percent == 100 || !g_online.load()) return;
  const int64_t rate = static_cast<int32_t>(ctx.r3.u32);
  ctx.r3.u64 = static_cast<uint32_t>(static_cast<int32_t>(rate * percent / 100));
}

// The Game Awards total (r3 the manager), worked out once at a game's end for the user's own team:
// side 0 home, 1 away, from the byte at +16 as the game itself picks it.
extern "C" REX_FUNC(sub_82FEB190) {
  const uint32_t stats = REX_LOAD_U32(kTeamStats);
  if (!g_offline.load() || !stats) return __imp__sub_82FEB190(ctx, base);
  const uint32_t team = stats + (REX_LOAD_U8(ctx.r3.u32 + 16) ? 0 : kTeamStatsSize);
  const int passes = static_cast<int16_t>(REX_LOAD_U16(team + 2 * kStatPassAttempts));
  const int shots = static_cast<int16_t>(REX_LOAD_U16(team + 2 * kStatShots));
  const uint32_t actions = nhl::pad_activity::Count() - g_actions_at_start.load();
  const float repeated = nhl::pad_activity::Repeated(g_actions_at_start);
  const bool macro = repeated > kMaxRepeated;
  const bool afk = passes + shots < kMinPlays || actions < kMinActions || macro;
  const uint32_t config = afk ? Config(ctx, base) : 0;
  const uint32_t fan = config + 8 * kFanSlot;
  const uint64_t fan_base = config ? REX_LOAD_U64(fan) : 0;
  if (config) REX_STORE_U64(fan, 0);
  t_no_coins = afk;
  __imp__sub_82FEB190(ctx, base);
  t_no_coins = false;
  if (config) REX_STORE_U64(fan, fan_base);
  REXLOG_INFO("[hut-coins] offline game: {} passes tried, {} shots, {} controller actions, {:.0f}% of them repeated to "
              "the moment: {}, {} coins", passes, shots, actions, 100 * repeated, macro ? "macro" : afk ? "AFK" : "played", ctx.r3.s32);
  const int64_t coins = ctx.r3.s32, left = g_left;
  if (left >= 0 && g_left_day == Day() && coins > 0) {
    if (coins > left) {
      REXLOG_INFO("[hut-coins] over the day's offline limit: {} of {} coins paid", left, coins);
      nhl::chat::PostMatchNotice("Daily offline limit reached", "This match paid " + std::to_string(left) +
                                 " coins. Online matches still pay in full.");
    }
    g_left = coins > left ? 0 : left - coins;
  }
  if (afk) nhl::chat::PostMatchNotice("No coins for this match", "You were away from the controller. Play the match to earn coins.");
}
