// EASHL rules: a major penalty no longer brings a game misconduct.
//
// A major (penalty flag 4) goes through sub_83481650(rules, player, type), which returns flag
// 32, a game misconduct, for some penalty types (3-6, 9, 18, 24, and 10 / 11 in some cases)
// unless the engine's gNeverCallGameMisconducts tunable (byte +29 of the tweak at 0x83C988F0)
// is set. Its caller (sub_83485BD0) ORs that into the penalty's flags, and the misconduct
// ejects the player: in EASHL a human who sat out a 5-minute major never came back and an AI
// took his place. In an EASHL game (Club, or Drop-In: Online Team Play with club rules) the
// hook answers "no misconduct": the 5 minutes stay, then the player plays on. Every other mode
// (Play Now, Versus, Online Team Play, HUT, offline) is untouched.
//
// Every copy in a match must decide the same way (the game is simulated in lockstep): the
// mode comes from the Blaze game's own attributes, which all players share, and it is set
// from the lobby on, before the puck drops.
//   OSDK_gameMode: 5 = EASHL Club; 3 = Online Team Play, whose EASHL Drop-In searches set
//   ClubRules (Online Team Play's leave it "abstain"); online/blazeserver/Presence.cs.
// Online Team Play itself plays by the standard rules, as the user asked (2026-10-31).
// A session made in the lobby (Create Game Session) says so itself: its Ejections attribute
// (online/client/lobby/session_settings.cpp) is "0" (off, the default: no game misconducts, whatever
// the club rules) or "1" (on: the standard rules, misconducts eject).
// The game's attributes (the SDK game, online/client/social/chat_hooks.cpp CurrentGame): a sorted list of
// 24-byte entries {char* name, u32 length, u32, char* value, u32 length, u32} from u32[game +
// 0xD8] to u32[game + 0xDC] (found on the test rig: OSDK_gameMode "3" in a Team Play lobby).

#include "online/client/match/private_roster.h"
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "online/client/network/online.h"

REX_EXTERN(__imp__sub_83481650);

namespace {

constexpr uint32_t kAttributes = 0xD8;  // game: first entry, then the end at +4
constexpr uint32_t kEntrySize = 24, kMaxEntries = 64;
constexpr int32_t kModeTeamPlay = 3, kModeClub = 5;

std::atomic<bool> g_eashl{false};
std::atomic<uint32_t> g_threes_seed{0};
std::atomic<bool> g_relay_game{false};
std::atomic<bool> g_eashl_fights{false};
// A lobby Team Play session's OTP Club Rules (its ClubRules attribute "0" / "1"), -1 otherwise.
std::atomic<int> g_session_club_rules{-1};
std::atomic<bool> g_format_patch{false}, g_format_host{false};
std::atomic<int> g_format_players{0}, g_format_request{0};
std::atomic<int> g_online_game_mode{-1};
std::atomic<bool> g_club_practice{false};
std::atomic<bool> g_afk_rules{false};  // AfkRules(), but for a friend's game

std::string GuestString(uint8_t *base, uint32_t va, uint32_t max) {
  std::string s;
  if (!va) return s;
  for (uint32_t i = 0; i < max; ++i) {
    const char c = char(REX_LOAD_U8(va + i));
    if (!c) break;
    s += c;
  }
  return s;
}

// A game attribute's value ("" when the game has none by that name). Runs eight times a pump
// (here and observer::OnGame), so names are compared in place, terminator included.
std::string Attribute(uint8_t *base, uint32_t game, const char *name) {
  const uint32_t first = REX_LOAD_U32(game + kAttributes), end = REX_LOAD_U32(game + kAttributes + 4);
  if (!first || end < first || end - first > kEntrySize * kMaxEntries) return "";
  const size_t size = std::strlen(name) + 1;
  for (uint32_t e = first; e + kEntrySize <= end; e += kEntrySize)
    if (const uint32_t at = REX_LOAD_U32(e); at && std::memcmp(REX_RAW_ADDR(at), name, size) == 0)
      return GuestString(base, REX_LOAD_U32(e + 12), 256);
  return "";
}

int32_t Number(const std::string &s) { return s.empty() ? -1 : int32_t(std::strtol(s.c_str(), nullptr, 10)); }

// The game's own OTP Club Rules (see the end of this file): bytes +8 (the setting) and +9 (on once
// it has been on: only boot clears it) of the setup at 0x83C172E0.
constexpr uint32_t kSetupClubRules = 0x83C172E0 + 8, kSetupClubRulesSeen = 0x83C172E0 + 9;

// In a lobby session every copy gets the same OTP Club Rules bytes, from the session (see the end
// of this file): Club Rules on = +8 off, +9 on; Club Rules off = both off.
void SetOwnClubRules(uint8_t *base, int session) {
  if (session < 0) return;
  const uint8_t seen = session == 1 ? 1 : 0;
  if (!REX_LOAD_U8(kSetupClubRules) && REX_LOAD_U8(kSetupClubRulesSeen) == seen) return;
  REXLOG_INFO("[match-rules] OTP Club Rules: the game's own setting {}/{} becomes 0/{} (lobby session, Club Rules {})",
              uint32_t(REX_LOAD_U8(kSetupClubRules)), uint32_t(REX_LOAD_U8(kSetupClubRulesSeen)), seen, session ? "on" : "off");
  REX_STORE_U8(kSetupClubRules, 0);
  REX_STORE_U8(kSetupClubRulesSeen, seen);
}

}  // namespace

namespace nhl::online {

uint32_t ThreesSeed() { return g_threes_seed.load(std::memory_order_relaxed); }

void UpdateMatchRules(PPCContext &ctx, uint8_t *base, uint32_t game, uint64_t game_id) {
  (void)ctx;
  std::string mode, club_rules, ejections, skaters;
  if (game) {
    mode = Attribute(base, game, "OSDK_gameMode");
    club_rules = Attribute(base, game, "ClubRules");
    ejections = Attribute(base, game, "Ejections");
    skaters = Attribute(base, game, "Skaters");
  }
  const int32_t m = Number(mode);
  custom::Session(game_id, m, [&](const char* name) { return Attribute(base, game, name); });
  // As the server tells them apart (online/blazeserver/ResultForwarder.cs IsEashl).
  bool eashl = m == kModeClub || (m == kModeTeamPlay && !club_rules.empty() && club_rules != "abstain");
  if (m == kModeTeamPlay && (ejections == "0" || ejections == "1")) eashl = ejections == "0";
  static std::string logged = "?";
  const std::string now = mode + "/" + club_rules + "/" + ejections + "/" + skaters;
  if (now != logged) {
    REXLOG_INFO("[match-rules] game {:08X}: OSDK_gameMode '{}', ClubRules '{}', Ejections '{}', Skaters '{}' -> {}",
                game, mode, club_rules, ejections, skaters,
                eashl ? "majors without game misconducts" : "standard rules");
    logged = now;
  }
  g_eashl.store(eashl, std::memory_order_relaxed);
  g_online_game_mode.store(m, std::memory_order_relaxed);
  const auto unset = [&](const char* name) { const std::string v = Attribute(base, game, name); return v.empty() || v == "0"; };
  g_club_practice.store(game && m == kModeTeamPlay && !unset("ClubIDPractice"), std::memory_order_relaxed);
  g_afk_rules.store(game && m > 0 && unset("MudCompetitionId") && unset("ClubIDPractice"), std::memory_order_relaxed);
  g_relay_game.store(m == kModeClub || m == kModeTeamPlay, std::memory_order_relaxed);
  // Club games and Team Play with OTP Club Rules on (EASHL Drop-In, a lobby session with Club
  // Rules on: "1"; Online Team Play leaves it "abstain", a lobby session with it off "0").
  g_eashl_fights.store(m == kModeClub || (m == kModeTeamPlay && !club_rules.empty() && club_rules != "abstain" &&
                                          club_rules != "0"),
                       std::memory_order_relaxed);
  // EASHL 3 on 3 (online/client/match/three_on_three.cpp): a lobby Team Play session with OTP Club Rules on
  // and Skaters 3 (the setting is only offered, and only sent, with Club Rules on), or a club match two
  // clubs searched for as 3 on 3 (online/client/lobby/club_format.cpp).
  const bool drop_in = m == kModeTeamPlay && club_rules == "1" && unset("ClubIDPractice");
  const bool arcade = drop_in && skaters == "33";
  g_format_host = drop_in && !arcade && Attribute(base, game, "RSFmt") == "host";
  const bool three = skaters == "3" && (m == kModeClub || (m == kModeTeamPlay && club_rules == "1"));
  g_threes_seed.store(arcade ? uint32_t(game_id ^ (game_id >> 32)) : 0, std::memory_order_relaxed);
  SetThreeOnThreeSession(three || arcade, arcade);
  g_session_club_rules.store(m == kModeTeamPlay && (club_rules == "0" || club_rules == "1") ? club_rules == "1" : -1,
                             std::memory_order_relaxed);
  SetOwnClubRules(base, g_session_club_rules.load(std::memory_order_relaxed));
  // Spectating (C8/C9): the game's RSOBS/RSREL/RSDLY/RSMODE/RSWCH attributes.
  nhl::observer::OnGame(game, [&](const char *name) { return Attribute(base, game, name); });
  // Joining the match in progress: who takes which position next (RSJOIN, online/client/spectating/midjoin.h).
  const std::string rsjoin = game ? Attribute(base, game, "RSJOIN") : std::string();
  nhl::midjoin::Announce(rsjoin);
  // A spectator choosing a position: the open ones (RSOPEN) and the claims Blaze holds (RSWAIT).
  nhl::midjoin::OnSeats(game ? Attribute(base, game, "RSOPEN") : std::string(),
                        game ? Attribute(base, game, "RSWAIT") : std::string(), rsjoin);
}

void EnableFormatBoard() { g_format_patch = true; }
void SetFormatBoard(int players) {
  g_format_players = players;
}
int FormatPlayers() { return g_format_players.load(); }
bool FormatHost() { return g_format_host && FormatPlayers() > 0; }
bool RequestFormat(int skaters) {
  if (!FormatHost() || (skaters != 3 && skaters != 5) ||
      (skaters == 3 && FormatPlayers() > 8) || ThreeOnThree() == (skaters == 3)) return false;
  g_format_request = skaters;
  return true;
}
std::string FormatMessage(uint64_t game_id) {
  static uint64_t announced = 0;
  const int requested = g_format_request.exchange(0);
  if (!game_id || !g_format_patch || LobbySessionClubRules() != 1) {
    announced = 0;
    return {};
  }
  if (!FormatPlayers()) return {};
  if (announced != game_id) {
    announced = game_id;
    return "board";
  }
  if (requested && FormatHost()) return std::to_string(requested);
  return {};
}

bool EashlRules() { return g_eashl.load(std::memory_order_relaxed); }
bool EashlFights() { return g_eashl_fights.load(std::memory_order_relaxed); }
bool TeamPlayGame() { return g_relay_game.load(std::memory_order_relaxed); }
bool OnlineTeamPlay() { return g_online_game_mode.load(std::memory_order_relaxed) == kModeTeamPlay; }
bool LobbySession() { return g_session_club_rules.load(std::memory_order_relaxed) >= 0; }
bool ClubPractice() { return g_club_practice.load(std::memory_order_relaxed); }
bool AfkRules() { return g_afk_rules.load(std::memory_order_relaxed) && !(OnlineGameMode() == 1 && InFriendGame()); }
int OnlineGameMode() { return g_online_game_mode.load(std::memory_order_relaxed); }
int LobbySessionClubRules() { return g_session_club_rules.load(std::memory_order_relaxed); }

// Co-op Play a Friend (online/client/lobby/coop_versus_assets.inc): an Online Versus game (OSDK_gameMode 1; not HUT,
// Team Play or EASHL) this console reached through a friend invite, sent or accepted (InFriendGame:
// ranked and lobby-room games against strangers are not). NHL_COOP_VERSUS=0 turns it off.
bool CoopVersus() {
  static const bool off = [] { const char *v = std::getenv("NHL_COOP_VERSUS"); return v && *v == '0'; }();
  return !off && OnlineGameMode() == 1 && !TeamPlayGame() && InFriendGame();
}

}  // namespace nhl::online

// sub_83481650(rules, player, penalty type): the game misconduct a major brings (32) or 0.
extern "C" REX_FUNC(sub_83481650) {
  if (g_eashl.load(std::memory_order_relaxed)) {
    REXLOG_INFO("[match-rules] EASHL: major (type {}) without a game misconduct", int32_t(ctx.r5.u32));
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_83481650(ctx, base);
}

// OTP Club Rules, the game's own: the setup at 0x83C172E0, byte +8 (the setting) and +9 (on once it
// has been on; only boot clears it). sub_8313A340(_, on) sets them as a copy makes or joins a
// session, from the copy's own state, not from the session, so copies in one lobby session can
// disagree: one that ever had Club Rules on (the Create Game Session screen starts with it on)
// keeps +9 on, one that never did has it off.
// Readers: the method at +40 of the setup object at u32[0x83B6DD60] (sub_831408C0: +9), behind
// ION_GameSetup.IsClubRulesEnabled (sub_832EFF40, by the game setup service's sub_82AB7AE0) and
// called straight by sub_82A712C0 and sub_834544B0; and native code that reads the bytes itself.
// Team Play's screens decide by it: with it on, the side select lists the positions without "Any";
// with it off, the list starts with "Any" (control any player) (custom library NPlayerStrategy
// GetPositionNames / GetNextScreen, nhlsideselectscreen). The native lobby code decides by the
// bytes: a copy with Club Rules on sends the others a 653-byte lobby message after Position Lock
// and waits for theirs before it reports itself loaded.
// 0.24.1 overrode only sub_82AB7AE0, so the screens agreed but the native code did not: in every
// Club Rules off session since (11-11/12), the host had it on, sent its message and sat on "Please
// Wait" for the guests' (they had it off and sent none) until "You have lost your connection to
// the other player(s)", while the guests loaded and waited for the host (rig: forcing a guest's
// bytes off reproduces it). 0.25.0 gave every copy the session's ClubRules as its own, so in a
// Club Rules on session every copy had it on, and every match of 3 or more players crashed one or
// more copies as it loaded (call to 0 in sub_82E78C30, heap faults; prod: no lobby match of 3+
// loaded after that release; rig: 3 copies, 2 v 1, every run; 2 players still loaded). The game
// itself, as a copy joins a Club Rules on session, calls the setter with 1 then 0 and the vtable
// +44 setter (sub_8313A320: +9 = on while +8 is off) with 1, so 0.24.1 played those sessions,
// with up to 12 players, at +8 0 / +9 1 on every copy (prod host log 11-13: 1/1, then 0/1). 0.25.1
// kept both off in every lobby session: that stopped the crash but also the native EASHL lobby
// exchange (it goes by +9), so Club Rules on games had no pros (random builds, then roster NHL
// players once #164 held humans to roster entries), no locked positions (line changes at every
// whistle) and 3v3 players left in the stands. Now every copy of a lobby session gets 0/1 with Club
// Rules on and 0/0 with it off, after both setters and when the session is known
// (UpdateMatchRules). The screens get the session's from the method.
REX_EXTERN(__imp__sub_8313A340);
extern "C" REX_FUNC(sub_8313A340) {
  __imp__sub_8313A340(ctx, base);
  SetOwnClubRules(base, g_session_club_rules.load(std::memory_order_relaxed));
}

REX_EXTERN(__imp__sub_8313A320);
extern "C" REX_FUNC(sub_8313A320) {
  __imp__sub_8313A320(ctx, base);
  SetOwnClubRules(base, g_session_club_rules.load(std::memory_order_relaxed));
}

REX_EXTERN(__imp__sub_831408C0);
extern "C" REX_FUNC(sub_831408C0) {
  __imp__sub_831408C0(ctx, base);
  const int session = g_session_club_rules.load(std::memory_order_relaxed);
  if (session < 0) return;
  const bool own = (ctx.r3.u32 & 0xFF) != 0;
  if (own != (session == 1)) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 20)
      REXLOG_INFO("[match-rules] OTP Club Rules: the game's setup says {}, the session {}: {}", own ? "on" : "off",
                  session ? "on" : "off", session ? "on" : "off");
  }
  ctx.r3.u64 = session == 1 ? 1 : 0;
}
