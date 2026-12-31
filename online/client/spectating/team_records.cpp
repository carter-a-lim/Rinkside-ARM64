// The team records of a HUT or GM Connected match, for spectators.
//
// Before a match each player's copy sends the other only a summary of its own team (sub_832120B0, 664 bytes), and both
// build the two 38,520-byte records from it and what they have: the cards of the HUT packet, the league's rosters. A
// spectator's copy has neither, so it would play the match with other players. The first player's copy therefore sends
// the finished records to the relay once, at StartMatch (behind the loading screen, about 1/10 of their size packed),
// and the relay gives them to every spectator ahead of the input (relay stream.rs, TEAMS). Versus, Team Play and EASHL
// do not send any: their teams are the roster's, and TakeMatchTeams (midjoin_teams.cpp) names them.
//
// With them goes the match's settings record (kind 2: the arena at +96, the home side's share of the crowd at +88). The
// match load builds it from the club's cards; a spectator's came out as another arena, and its puck left the players'.
//
// A lobby's teams go the same way by their ids alone ("RSTD", "TMS1", four words: SendMatchTeams), from every player's
// copy once its match is set up. The checkpoint names them too, but there is none before the first faceoff: a copy that
// joined during the opening kept the two teams it had last, so other ratings, lines and starting goalies than the
// players' (prod games 13259, 13398 and 13415, 2026-12-28).
//
// The match's store holds them at gd + 0x7C + 4 x team; the sim copies them from there every tick (sub_8289FF38).
#include "online/client/spectating/team_records.h"

#include "offline/threes/lineup.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"
#include "online/client/spectating/c1.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_82C37508);
REX_EXTERN(__imp__sub_833E5450);
REX_EXTERN(__imp__sub_833E53B8);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C, kRecords = 0x7C, kLocalSlot = 0x83D18BF1;
constexpr uint32_t kSimRecords = 0x83C1D610;  // u32: the sim's two records, one after the other
constexpr uint32_t kTeam = 38520;
constexpr uint32_t kSettingsKind = 2, kSettingsRecord = 0x2C, kSettings = 124;
constexpr uint32_t kAll = 2 * kTeam + kSettings;
// Where the match's load writes the two records with its own words in them (sub_82A2B7B0's part of sub_82A2A5D0).
constexpr uint32_t kLoadWrites[] = {0x82A2B744, 0x82A2B760};
// Words that differ between two copies of a match in step (desync_trace.cpp): each copy keeps its own.
constexpr uint32_t kPerCopy[] = {72, 76, 1228, 38032, 38504, 38508};

std::atomic<bool> g_own{false};
std::mutex g_mutex;
std::vector<uint8_t> g_packed;  // under g_mutex

uint32_t RecordOf(uint8_t* base, uint32_t team) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  return gd ? REX_LOAD_U32(gd + kRecords + 4 * team) : 0;
}

uint32_t SettingsOf(uint8_t* base) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  return gd ? REX_LOAD_U32(gd + kSettingsRecord) : 0;
}

// Runs of {u16 zeros, u16 literals, literals}.
std::vector<uint8_t> Pack(const std::vector<uint8_t>& raw) {
  std::vector<uint8_t> out{'R', 'S', 'T', 'D'};
  auto put = [&](size_t n) { out.push_back(uint8_t(n)), out.push_back(uint8_t(n >> 8)); };
  for (size_t at = 0; at < raw.size();) {
    const size_t zeros_at = at;
    while (at < raw.size() && !raw[at] && at - zeros_at < 0xFFFF) ++at;
    const size_t from = at;
    // Four zeros in a row cost less as a run of their own.
    while (at < raw.size() && at - from < 0xFFFF &&
           !(at + 4 <= raw.size() && !raw[at] && !raw[at + 1] && !raw[at + 2] && !raw[at + 3])) ++at;
    put(from - zeros_at), put(at - from);
    out.insert(out.end(), raw.begin() + from, raw.begin() + at);
  }
  return out;
}

// Empty unless it is exactly the two teams and the settings.
std::vector<uint8_t> Unpack(const std::vector<uint8_t>& in) {
  std::vector<uint8_t> raw;
  if (in.size() < 4 || std::memcmp(in.data(), "RSTD", 4) != 0) return raw;
  size_t at = 4;
  while (at + 4 <= in.size()) {
    const size_t zeros = in[at] | size_t(in[at + 1]) << 8, count = in[at + 2] | size_t(in[at + 3]) << 8;
    at += 4;
    if (count > in.size() - at || raw.size() + zeros + count > kAll) return {};
    raw.resize(raw.size() + zeros);
    raw.insert(raw.end(), in.begin() + at, in.begin() + at + count);
    at += count;
  }
  if (at != in.size() || raw.size() != kAll) return {};
  return raw;
}

std::vector<uint8_t> Read(uint8_t* base) {
  std::vector<uint8_t> raw(kAll);
  const uint32_t settings = SettingsOf(base);
  if (!settings) return {};
  std::memcpy(raw.data() + 2 * kTeam, REX_RAW_ADDR(settings), kSettings);
  for (uint32_t team = 0; team < 2; ++team) {
    const uint32_t record = RecordOf(base, team);
    if (!record) return {};
    std::memcpy(raw.data() + team * kTeam, REX_RAW_ADDR(record), kTeam);
    for (const uint32_t word : kPerCopy) std::memset(raw.data() + team * kTeam + word, 0, 4);
  }
  return raw;
}

void Put(uint8_t* base, uint32_t record, const std::vector<uint8_t>& raw, uint32_t team) {
  uint32_t words[std::size(kPerCopy)];
  for (size_t i = 0; i < std::size(kPerCopy); ++i) words[i] = REX_LOAD_U32(record + kPerCopy[i]);
  std::memcpy(REX_RAW_ADDR(record), raw.data() + team * kTeam, kTeam);
  for (size_t i = 0; i < std::size(kPerCopy); ++i) REX_STORE_U32(record + kPerCopy[i], words[i]);
}

}  // namespace

namespace nhl::observer {

void NoteOwnTeams(bool own) { g_own.store(own, std::memory_order_relaxed); }

void SendTeamRecords(uint8_t* base) {
  if (On() || !RelayPort() || !g_own.load(std::memory_order_relaxed) || REX_LOAD_U8(kLocalSlot) != 0) return;
  const std::vector<uint8_t> raw = Read(base);
  if (!raw.empty()) nhl::c1::SendTeams(Pack(raw));
}

void SendMatchTeams(uint8_t* base) {
  // The matches NoteMatchTeams runs for (observer.cpp), less those whose records go instead.
  if (On() || !RelayPort() || g_own.load(std::memory_order_relaxed) || REX_LOAD_U8(kLocalSlot) >= 12) return;
  if (!nhl::online::TeamPlayGame() && nhl::online::OnlineGameMode() != 1) return;
  const nhl::midjoin::MatchTeams teams = nhl::midjoin::TeamsOfMatch();
  if (!teams.set) return;
  std::vector<uint8_t> out{'R', 'S', 'T', 'D', 'T', 'M', 'S', '1'};
  for (const uint32_t id : {teams.team[0], teams.team[1], teams.uniform[0], teams.uniform[1]})
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(id >> (8 * i)));
  nhl::c1::SendTeams(std::move(out));
}

nhl::midjoin::MatchTeams StreamMatchTeams(int ms) {
  // NHL_JOIN_TEAMS=0: no teams but the checkpoint's, as before (a rig shows the difference with it).
  static const bool on = [] { const char* v = std::getenv("NHL_JOIN_TEAMS"); return !(v && *v == '0'); }();
  nhl::midjoin::MatchTeams teams;
  if (!on || g_own.load(std::memory_order_relaxed)) return teams;
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  for (;;) {
    {
      std::lock_guard lock(g_mutex);
      if (g_packed.size() == 24 && std::memcmp(g_packed.data(), "RSTDTMS1", 8) == 0) {
        const auto word = [](size_t i) {
          const uint8_t* p = g_packed.data() + 8 + 4 * i;
          return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        };
        teams.team = {word(0), word(1)};
        teams.uniform = {word(2), word(3)};
        teams.set = true;
        return teams;
      }
    }
    if (std::chrono::steady_clock::now() >= until) return teams;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

void KeepTeamRecords(std::vector<uint8_t> packed) {
  std::lock_guard lock(g_mutex);
  g_packed = std::move(packed);
}

bool TakeTeamRecords(uint8_t* base, const char* when) {
  if (!On() || !g_own.load(std::memory_order_relaxed)) return true;
  std::vector<uint8_t> raw;
  {
    std::lock_guard lock(g_mutex);
    raw = Unpack(g_packed);
  }
  const std::vector<uint8_t> own = Read(base);
  if (raw.empty() || own.empty()) {
    REXLOG_WARN("[teams] {}: no team records{}", when, own.empty() ? " of this copy's to replace" : " from the players");
    return false;
  }
  size_t differ = 0;
  for (size_t i = 0; i < raw.size(); ++i) differ += raw[i] != own[i];
  // The sim's working copies, read from the store while the match loads: its first tick writes them back.
  const uint32_t sim = REX_LOAD_U32(kSimRecords);
  for (uint32_t team = 0; team < 2; ++team) {
    Put(base, RecordOf(base, team), raw, team);
    if (sim) Put(base, sim + team * kTeam, raw, team);
  }
  std::memcpy(REX_RAW_ADDR(SettingsOf(base)), raw.data() + 2 * kTeam, kSettings);
  REXLOG_INFO("[teams] {}: the players' two team records and settings, {} bytes were different here", when, differ);
  return true;
}

// Before the match load stores its settings: it goes on to load the arena from the same buffer.
static void TakeSettings(uint8_t* base, uint32_t buffer) {
  if (!On() || !g_own.load(std::memory_order_relaxed)) return;
  std::lock_guard lock(g_mutex);
  const std::vector<uint8_t> raw = Unpack(g_packed);
  if (!raw.empty()) std::memcpy(REX_RAW_ADDR(buffer), raw.data() + 2 * kTeam, kSettings);
}

}  // namespace nhl::observer

// "This is an Ultimate Team game": from the menus' mode, 1005 on the players' copies. A spectator comes past those
// menus (18), so its match gave every line full chemistry (sub_82F70F18): other ratings, and out of step from the
// first faceoff on.
static bool WatchesHut() { return nhl::observer::On() && nhl::online::OnlineGameMode() == 6; }
extern "C" REX_FUNC(sub_833E5450) {
  if (!WatchesHut()) return __imp__sub_833E5450(ctx, base);
  ctx.r3.u64 = 1;
}
extern "C" REX_FUNC(sub_833E53B8) {
  if (!WatchesHut()) return __imp__sub_833E53B8(ctx, base);
  ctx.r3.u64 = 1;
}

// The match store's write (r3 store, r4 team, r5 kind: 2 the settings, 6 a team's record; r6 from, r7 bytes).
extern "C" REX_FUNC(sub_82C37508) {
  const uint32_t kind = ctx.r5.u32, team = ctx.r4.u32, lr = uint32_t(ctx.lr);
  if (kind == kSettingsKind && ctx.r7.u32 == kSettings) nhl::observer::TakeSettings(base, ctx.r6.u32);
  if (kind == 6 && team < 2 && lr == kLoadWrites[team] && ctx.r7.u32 == kTeam)
    nhl::threes::PrepareTeam(base, team, ctx.r6.u32);
  __imp__sub_82C37508(ctx, base);
  if (kind == 6 && lr == kLoadWrites[team & 1] && nhl::observer::On()) nhl::observer::TakeTeamRecords(base, "match load");
}
