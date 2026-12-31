// Lobby Team Play sessions: every human starts the match at the position they picked.
//
// Players reported picking C (or any skater) in an EASHL lobby session and playing the goalie, and
// OTP Club Rules not holding anyone to a position. The side select (and Position Lock) record each
// player's pick, but the native lineup never takes it: a joining human gets the first free entry of
// their team's lineup (sub_829D8E90), so the humans of a team fill C, RW, LW, RD, LD, G in join
// order (a sixth is the goalie whatever they picked), each with no player of their own (+0x28 -1:
// "Any", any skater the game hands them). With the game's own Club Rules on, its native lobby
// exchange placed them; that exchange stays off in lobby sessions (online/client/match/match_rules.cpp: it
// crashed every match of 3 or more players), and nothing else did.
//
// Now, as each copy starts the game, the side select's start loop reports every user's pick (for
// each team, for each user: GetUserAtIndex -> GetPosition -> NPlayerStrategy.SetPositionLock; its
// traces "GetUserByAdaptorData: user = <name>", "NHLOTPUser::GetPosition: position: <n>",
// "nPlayerLib::setPositionLock" come through the Apt trace callback, shared/frontend/apt_trace.cpp, on every
// build). With Club Rules off (the only sessions placed here) Position Lock lists "Any" first and a
// pick is its row (Any 0, C 1 ... G 6), so it is read one lower (Any: no pick); taken as the position
// itself, every pick was played one row down (LD in goal, LW at RD, C at RW, Any at C).
// Every copy runs the same loop over the same arbitrated picks. Then, before the controller
// pass (sub_8313D6F0, setup state 3, once a match), each team's lineup puts each human with a pick
// in that position's entry and holds them to its player (+0x28), on every copy alike.
//
// Lineup: u32 [gd + 0x68 + 4 x team], gd = u32 [0x83BFE99C]; six 48-byte entries a team, the entry
// index the position (NHLOTPUser's C 0, RW 1, LW 2, RD 3, LD 4, G 5). An entry: +0 the owner
// (FFFFFFFF a CPU, 0 the local player, game index << 8 a remote one), +4 the gamertag, +0x28 the
// roster player the human is held to (-1 none).
// That player is the team's first-line player at the position, read from the match's team data the
// way the EASHL CreatedPlayer apply (sub_832170E0, 0x83217178-0x83217204) gets it for sub_83147D20:
// a 38520-byte team data allocated (sub_82E53E80(38520, 15, name 0x8216B378, 0, 16, 0)),
// constructed (sub_82C38988), filled from the game data (sub_82C35328(gd, team, 6, data, 38520)),
// then destroyed (sub_833FBEA0) and freed (sub_828A3478). The bytes: LW +38036, C +38037, RW
// +38038, LD +38048, RD +38049, G +38086. The fixed numbers this used before (C 1, RW 2, LW 0,
// RD 13, LD 12, G 18) are an EASHL club team's, where they were measured; an NHL team lists its
// players in another order (rig, Club Rules off: team 0 C 0, RW 1, LW 6, RD 11, LD 9), so Team Play
// humans were held to depth players and watched from the bench (2026-11-19 report: a LW pick played
// the 2nd-line RW, a C pick the 3rd-line RW). The match's own team data shows the same first line at
// the first faceoff ("first line in the match's team data"). A byte that is not a roster player (or
// no team data) falls back to the fixed number.
// With Club Rules on the lobby exchange brings each human's position with them (entry +0x18), and the
// CreatedPlayer apply after the controller pass holds them to its player, but they too sit in join order.
// A mid-match join takes the entry index for the position (online/client/spectating/midjoin.cpp): a match
// with a LD picked first offered "LD" while he played it, and gave the joiner's build to him. So the same
// placing runs there from +0x18, which a joiner's copy has as well (PlaceClubRules).
// NHL_LOBBY_POSITIONS=0 turns it off (the lineup is still logged).

#include <algorithm>
#include <sstream>
#include <chrono>
#include <optional>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/live_score.h"
#include "online/client/match/private_roster.h"
#include "online/client/social/chat.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "shared/input/ps_buttons.h"
#include "shared/media/vp6_bridge.h"
#include <atomic>
#include <charconv>
#include "online/client/network/online.h"

namespace {

constexpr uint32_t kGameData = 0x83BFE99C;
constexpr uint32_t kEntry = 48, kEntries = 6, kPosition = 0x18, kHeld = 0x28;
constexpr uint32_t kUsers = 0x83C172EC + 4;  // u32[12]: the user records
constexpr uint32_t kCpu = 0xFFFFFFFFu;
constexpr const char *kPositions[] = {"C", "RW", "LW", "RD", "LD", "G"};
constexpr int32_t kPositionPlayer[] = {1, 2, 0, 13, 12, 18};
constexpr uint32_t kTeamBytes = 38520, kTeamDataName = 0x8216B378;
constexpr uint32_t kLineOne[] = {38037, 38038, 38036, 38049, 38048, 38086};  // by entry: C RW LW RD LD G

std::mutex g_mutex;
std::map<std::string, int> g_picks;  // gamertag -> position, from the last start loop
std::string g_user;                  // the start loop's current user and position
int g_position = -1;

bool Enabled() {
  static const bool on = [] { const char *v = std::getenv("NHL_LOBBY_POSITIONS"); return !v || *v != '0'; }();
  return on;
}

// The team's first-line players by lineup entry (see the header); -1 where none could be read.
std::array<int32_t, kEntries> FirstLine(PPCContext &ctx, uint8_t *base, uint32_t gd, uint32_t team) {
  std::array<int32_t, kEntries> out;
  out.fill(-1);
  // sub_82C35328 ignores r7: it copies u32[gd + 4 x (34 + team)] bytes from u32[gd + 4 x (31 + team)].
  if (!REX_LOAD_U32(gd + 4 * (31 + team)) || REX_LOAD_U32(gd + 4 * (34 + team)) > kTeamBytes) return out;
  const PPCContext saved = ctx;
  ctx.r3.u64 = kTeamBytes;
  ctx.r4.u64 = 15;
  ctx.r5.u64 = kTeamDataName;
  ctx.r6.u64 = 0;
  ctx.r7.u64 = 16;
  ctx.r8.u64 = 0;
  sub_82E53E80(ctx, base);
  uint32_t data = ctx.r3.u32;
  if (data) {
    sub_82C38988(ctx, base);
    data = ctx.r3.u32;
  }
  if (data) {
    ctx.r3.u64 = gd;
    ctx.r4.u64 = team;
    ctx.r5.u64 = 6;
    ctx.r6.u64 = data;
    ctx.r7.u64 = kTeamBytes;
    sub_82C35328(ctx, base);
    for (uint32_t e = 0; e < kEntries; ++e) out[e] = int8_t(REX_LOAD_U8(data + kLineOne[e]));
    ctx.r3.u64 = data;
    sub_833FBEA0(ctx, base);
    ctx.r3.u64 = data;
    sub_828A3478(ctx, base);
  }
  ctx = saved;
  return out;
}

int32_t PositionPlayer(const std::array<int32_t, kEntries> &line, uint32_t entry) {
  const int32_t p = line[entry];
  const bool goalie = entry == 5;
  if (p < 0 || p >= 40 || (goalie && p != 18 && p != 19) || (!goalie && (p == 18 || p == 19))) return kPositionPlayer[entry];
  return p;
}

std::string Name(uint8_t *base, uint32_t at) {
  std::string s;
  for (uint32_t i = 0; i < 24; ++i) {
    const char c = char(REX_LOAD_U8(at + i));
    if (!c) break;
    s += c;
  }
  return s;
}

std::string Humans(uint8_t *base, uint32_t lineup) {
  std::string humans;
  for (uint32_t e = 0; e < kEntries; ++e) {
    const uint32_t at = lineup + e * kEntry;
    const uint32_t owner = REX_LOAD_U32(at);
    if (owner == kCpu) continue;
    humans += fmt::format(" {}={}(owner {:X}, held to {})", kPositions[e], Name(base, at + 4), owner,
                          int32_t(REX_LOAD_U32(at + kHeld)));
  }
  return humans.empty() ? " no humans" : humans;
}

void LogLineups(uint8_t *base, const char *why) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (!gd) return;
  for (uint32_t team = 0; team < 2; ++team)
    if (const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team))
      REXLOG_INFO("[lineup] {} team {}:{}", why, team, Humans(base, lineup));
}

// Every entry's raw bytes, to compare copies: a field one copy writes for itself only shows here.
void LogLineupBytes(uint8_t *base, const char *why) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (!gd) return;
  for (uint32_t team = 0; team < 2; ++team)
    if (const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team))
      for (uint32_t e = 0; e < kEntries; ++e) {
        std::string hex;
        for (uint32_t i = 0; i < kEntry; ++i) hex += fmt::format("{:02X}", REX_LOAD_U8(lineup + e * kEntry + i));
        REXLOG_INFO("[lineup] {} bytes team {} {}: {}", why, team, kPositions[e], hex);
      }
}

// One team's lineup with every human who picked a position (`pick`: by entry, -1 none) in that position's
// entry. The others keep their entry when it is free, else take the first free one (CPU entries fill the
// rest in their order). Two humans with one position (never, the side select refuses it): the first keeps
// it. Returns where each entry went.
std::array<int, kEntries> Arrange(uint8_t *base, uint32_t lineup, const std::array<int, kEntries> &pick) {
  std::array<std::array<uint8_t, kEntry>, kEntries> was{};
  std::array<int, kEntries> to{};
  std::array<bool, kEntries> human{}, taken{};
  to.fill(-1);
  for (uint32_t e = 0; e < kEntries; ++e) {
    std::memcpy(was[e].data(), REX_RAW_ADDR(lineup + e * kEntry), kEntry);
    human[e] = REX_LOAD_U32(lineup + e * kEntry) != kCpu;
  }
  for (uint32_t e = 0; e < kEntries; ++e) {
    if (!human[e] || pick[e] < 0 || pick[e] >= int(kEntries) || taken[pick[e]]) continue;
    to[e] = pick[e];
    taken[pick[e]] = true;
  }
  for (int pass = 0; pass < 2; ++pass)  // humans without a pick first, then the CPUs
    for (uint32_t e = 0; e < kEntries; ++e) {
      if (to[e] >= 0 || human[e] != (pass == 0)) continue;
      int t = taken[e] ? -1 : int(e);
      for (uint32_t f = 0; t < 0 && f < kEntries; ++f)
        if (!taken[f]) t = int(f);
      to[e] = t;
      taken[t] = true;
    }
  for (uint32_t e = 0; e < kEntries; ++e) std::memcpy(REX_RAW_ADDR(lineup + to[e] * kEntry), was[e].data(), kEntry);
  return to;
}

// Club Rules on (see the header), on every copy alike. The user records name the entry too (+84 team, +88
// entry), and the drop handler looks a leaver up by it (sub_8313DFB8).
void PlaceClubRules(uint8_t *base, uint32_t team, uint32_t lineup) {
  constexpr int kEntryOf[] = {5, 4, 3, 2, 0, 1};  // by +0x18: G, LD, RD, LW, C, RW
  std::array<int, kEntries> pick{};
  pick.fill(-1);
  for (uint32_t e = 0; e < kEntries; ++e) {
    const uint32_t at = lineup + e * kEntry, position = REX_LOAD_U32(at + kPosition);
    if (REX_LOAD_U32(at) == kCpu) continue;
    if (REX_LOAD_U32(at + kHeld) != 0xFFFFFFFFu) return;  // held already: not a match's start but a hand-over
    if (position < kEntries) pick[e] = kEntryOf[position];
  }
  const auto to = Arrange(base, lineup, pick);
  bool moved = false;
  for (uint32_t e = 0; e < kEntries; ++e) moved |= to[e] != int(e);
  if (!moved) return;
  for (uint32_t i = 0; i < 12; ++i) {
    const uint32_t user = REX_LOAD_U32(kUsers + 4 * i);
    if (!user || REX_LOAD_U32(user + 84) != team) continue;
    if (const uint32_t e = REX_LOAD_U32(user + 88); e < kEntries) REX_STORE_U32(user + 88, uint32_t(to[e]));
  }
  REXLOG_INFO("[lineup] team {} placed by position:{}", team, Humans(base, lineup));
}

// Club Rules off: every human who picked a position, held to its player.
void Place(uint8_t *base, uint32_t team, uint32_t lineup, const std::array<int32_t, kEntries> &line,
           const std::map<std::string, int> &picks) {
  std::array<int, kEntries> wanted{};
  wanted.fill(-1);
  auto human = [&](uint32_t e) { return REX_LOAD_U32(lineup + e * kEntry) != kCpu; };
  for (uint32_t e = 0; e < kEntries; ++e)
    if (const auto pick = picks.find(Name(base, lineup + e * kEntry + 4)); human(e) && pick != picks.end()) wanted[e] = pick->second;
  const auto to = Arrange(base, lineup, wanted);
  bool moved = false;
  for (uint32_t e = 0; e < kEntries; ++e) moved |= to[e] != int(e);
  for (uint32_t e = 0; e < kEntries; ++e) {
    if (!human(e)) continue;
    const auto pick = picks.find(Name(base, lineup + e * kEntry + 4));
    if (pick == picks.end() || pick->second != int(e)) continue;
    const int32_t player = PositionPlayer(line, e);
    if (player != kPositionPlayer[e])
      REXLOG_INFO("[lineup] team {} {}: the team's first-line player is roster {} (not {})", team, kPositions[e], player,
                  kPositionPlayer[e]);
    if (int32_t(REX_LOAD_U32(lineup + e * kEntry + kHeld)) != player) moved = true;
    REX_STORE_U32(lineup + e * kEntry + kHeld, uint32_t(player));
  }
  if (moved) REXLOG_INFO("[lineup] picks placed:{}", Humans(base, lineup));
}

}  // namespace

namespace nhl::online {

// The room movie reports whole snapshots. Never expose its player names to
// the session picker, or change the selected game when another user joins.
namespace {
std::mutex g_room_mutex;
RoomGrid g_room;
std::vector<RoomSession> g_building;
bool g_room_visible = false;
bool g_full_menu = false;
RoomForm g_form{};
bool g_cancel = false, g_submit = false;
std::string g_name, g_secret;
std::map<int,LobbyRow> g_rows;
int g_cursor = 0, g_click = -1;
bool g_select_only = false;   // the pointed item is only selected, not opened
std::string g_target;
std::chrono::steady_clock::time_point g_clicked;
thread_local std::optional<std::string> g_text;
thread_local int g_reply = -1;
// One 250 ms heartbeat from the native side board. Expire it if the game
// disconnects without delivering the timeline's normal exit callback.
std::atomic<int> g_board_count{0};
std::atomic<int64_t> g_board_expiry{0};
int64_t BoardTime() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool SonyPrompts() { return nhl::ps_buttons::PlayStationPad(); }

void RoomTrace(std::string_view line) {
  if (line == "?versusRosters" || line == "?teamRosters") {
    g_text = std::to_string(custom::OptionCount(line == "?versusRosters" ? 1 : 3));
    return;
  }
  if (line == "?rosterSlot") { g_text = std::to_string(custom::Selection()); return; }
  for (std::string_view key : {"?rosterOption ", "rosterSlot "}) {
    if (!line.starts_with(key)) continue;
    int slot = 0;
    std::from_chars(line.data() + key.size(), line.data() + line.size(), slot);
    if (key.front() == '?') g_text = custom::Option(slot);
    else custom::SelectOption(slot);
    return;
  }
  if (line == "?saveRoster") { g_reply = custom::OpenSaveList(); return; }
  if (line == "?rosterName") { g_text = custom::SuggestedName(); return; }
  if (line == "rosterDone") { custom::SaveListClosed(); return; }
#ifdef __APPLE__
  if (line == "?wipe") { g_reply = 0; return; }
#else
  if (line.starts_with("recap ")) { BroadcastRecap(line.substr(6)); return; }
  if (line == "?wipe") { g_reply = BroadcastWipeActive(); return; }
#endif
  if (line == "?sony") { g_reply = SonyPrompts(); return; }
  if (line == "quit") { nhl::observer::ScriptQuit(); return; }  // Stop Spectating (spectate_ui_assets.inc)
  if (line.starts_with("watch ")) {  // Spectate, in the room or the game browser (spectate_ui_assets.inc)
    uint64_t id = 0;
    std::from_chars(line.data() + 6, line.data() + line.size(), id);
    nhl::midjoin::WatchOnly();
    const auto started = nhl::observer::RequestSpectate(id);
    REXLOG_INFO("[observer] Spectate on game {} in the menus: {}", id,
                started == nhl::observer::SpectateRequest::Started ? "started" : "not possible now");
    return;
  }
  if (line.starts_with("board ")) {
    line.remove_prefix(6);
    int count = 0;
    auto [end, ec] = std::from_chars(line.data(), line.data()+line.size(), count);
    if (ec != std::errc{} || end != line.data()+line.size() || count < 0 || count > 12) count = 0;
    // This also registers clients reusing the generated movie on later launches.
    EnableFormatBoard();
    g_board_count = count;
    g_board_expiry = count ? BoardTime() + 1500 : 0;
    return;
  }
  if (line == "?format") {
    std::string label;
    if (OnlineTeamPlay() && LobbySessionClubRules() == 1 && NativeFormatPlayers()) {
      label = ArcadeThrees() ? "Arcade Threes" : ThreeOnThree() ? "3v3" : "5v5";
      if (FormatHost()) label += SonyPrompts()
          ? "     CREATE / SHARE / F6    LOBBY SETUP" : "     VIEW / F6    LOBBY SETUP";
    }
    g_text = std::move(label);
    return;
  }
  std::lock_guard lock(g_room_mutex);
  if (line == "open" || line == "close") {
    g_room = {};
    g_room.open = line == "open";
    g_rows.clear();
    g_cursor = 0;
    g_click = -1;
    g_form = RoomForm::None;
    g_secret.clear();
    g_building.clear();
    g_room_visible = false;
    return;
  }
  if (line.starts_with("row ")) {
    std::istringstream input{std::string(line.substr(4))};
    int index;
    std::string locked, name;
    if (input >> index >> locked && std::getline(input >> std::ws,name) && index >= 0)
      g_rows[index] = {name,index,locked == "true" || locked == "1"};
    return;
  }
  if (line == "create" || line == "password" || line == "dismiss") {
    g_form = line == "create" ? RoomForm::Create : line == "password" ? RoomForm::Password : RoomForm::None;
    g_cancel = g_submit = false;
    g_secret.clear();
    return;
  }
  if (line == "?full") { g_reply = g_full_menu; return; }
  if (line == "?cancel") { g_reply = g_cancel || !g_full_menu; return; }
  if (line == "?submit") { g_reply = g_submit; return; }
  if (line == "?name") { g_text = g_name; return; }
  if (line == "?secret") { g_text = std::move(g_secret); return; }
  if (line == "?mouse" || line == "?tile" || line == "?setting" || line == "?dialog" ||
      line == "?position" || line == "?enter") {
    g_reply = line == g_target && g_click >= 0 && std::chrono::steady_clock::now()-g_clicked < std::chrono::milliseconds(500);
    return;
  }
  if (line == "?select") { g_reply = g_select_only; g_select_only = false; return; }
  if (line == "?index") { g_text = std::to_string(g_click); g_click = -1; return; }
  if (line == "begin") {
    g_building.clear();
    return;
  }
  if (line == "end") {
    std::sort(g_building.begin(),g_building.end(),[](const auto& a,const auto& b) { return a.id < b.id; });
    g_building.erase(std::unique(g_building.begin(),g_building.end(),
        [](const auto& a,const auto& b) { return a.id == b.id; }),g_building.end());
    const auto id = g_room.games.empty() ? 0 : g_room.games[g_room.selected].id;
    const auto arcade = std::stable_partition(g_building.begin(), g_building.end(), [](const auto& game) { return !game.arcade; });
    g_room.regular = int(arcade - g_building.begin());
    g_room.games.swap(g_building);
    g_room.selected = std::max(0,std::min(g_room.selected,int(g_room.games.size())-1));
    for (int i=0;i<int(g_room.games.size());++i)
      if (g_room.games[i].id == id) g_room.selected = i;
    g_room.loaded = true;
    return;
  }
  const bool arcade = line.starts_with("arcade ");
  if (arcade || line.starts_with("game ")) {
    // "game <id> <band: format, then a lobby's count or a match's period and clock> <players>
    // <capacity> <RSLIVE> <RSNOPEN>"; Apt writes an attribute a game lacks as "undefined".
    std::istringstream in{std::string(line.substr(arcade ? 7 : 5))};
    std::vector<std::string> words;
    for (std::string w; in >> w;) words.push_back(w);
    const size_t n = words.size();
    RoomSession session{};
    if (n < 6 || !(std::istringstream(words[0]) >> session.id) || !session.id ||
        !(std::istringstream(words[n-4]) >> session.players) || session.players < 1 ||
        !(std::istringstream(words[n-3]) >> session.capacity) || (words[1] != "3v3" && words[1] != "5v5" && words[1] != "Arcade")) return;
    session.arcade = arcade || words[1] == "Arcade";
    session.three = session.arcade || words[1] == "3v3";
    session.capacity = std::min(session.capacity,session.three ? 8 : 12);
    session.live = words[n-2] == "1";
    for (size_t i = 2; i + 4 < n; ++i) session.state += (session.state.empty() ? "" : " ") + words[i];
    if (session.live) {
      // Only a match that takes joins says how many positions are open; the others can be watched.
      if (!(std::istringstream(words[n-1]) >> session.open)) session.open = 0;
    } else {
      session.open = session.capacity - session.players;
    }
    if (session.open > 0 || session.live) g_building.push_back(session);
    return;
  }
  if (!line.starts_with("?")) return;
  // A query and its native bool read run synchronously on the same Apt thread.
  g_reply = g_room_visible;
  if (!g_room_visible) return;
  const int count = int(g_room.games.size());
  int& index = g_room.selected;
  if (line.starts_with("?id ")) {
    g_reply = count && line.substr(4) == std::to_string(g_room.games[index].id);
  } else if (line == "?LEFT" && index > 0) --index;
  else if (line == "?RIGHT" && index+1 < count) ++index;
  else if (g_room.split()) {
    // Each format owns one horizontally paged row. Up/down changes
    // format in the same visible column, clamped to the shorter row.
    const int start = g_room.regular;
    if (line == "?UP" && index >= start) index = std::min((index-start)%kRoomColumns, start-1);
    if (line == "?DOWN" && index < start) index = std::min(start+index%kRoomColumns, count-1);
  } else if (line == "?UP" && index >= kRoomColumns) index -= kRoomColumns;
  else if (line == "?DOWN" && index/kRoomColumns < (count-1)/kRoomColumns)
    index = std::min(index+kRoomColumns,count-1);
}
}  // namespace

int NativeFormatPlayers() {
  const int players = g_board_count.load();
  return players && BoardTime() < g_board_expiry.load() ? players : 0;
}

int TakeRoomReply() {
  const int result = g_reply;
  g_reply = -1;
  return result;
}

RoomGrid RoomSessions() {
  std::lock_guard lock(g_room_mutex);
  return g_room;
}

bool TakeRoomText(std::string& text) {
  if (!g_text) return false;
  text = std::move(*g_text);
  g_text.reset();
  return true;
}

RoomForm CurrentRoomForm() {
  std::lock_guard lock(g_room_mutex);
  return g_form;
}

void SubmitRoomForm(bool cancel, std::string name, std::string password) {
  std::lock_guard lock(g_room_mutex);
  if (g_form == RoomForm::None || g_cancel || g_submit) return;
  g_cancel = cancel;
  g_submit = !cancel;
  g_name = std::move(name);
  g_secret = std::move(password);
}

LobbyRow LobbyInfo(const std::string& name) {
  std::lock_guard lock(g_room_mutex);
  if (name.empty()) return g_rows.contains(g_cursor) ? g_rows.at(g_cursor) : LobbyRow{};
  for (const auto& [i,row] : g_rows) if (row.name == name) return row;
  return {name,-1,false};
}

void PointAt(std::string_view query, int index, bool select) {
  std::lock_guard lock(g_room_mutex);
  g_select_only = select;
  g_target = query;
  g_click = index;
  g_clicked = std::chrono::steady_clock::now();
}

bool PickSession(uint64_t id) {
  std::lock_guard lock(g_room_mutex);
  for (int i=0;i<int(g_room.games.size());++i) {
    if (g_room.games[i].id != id) continue;
    g_room.selected = i;
    return true;
  }
  return false;
}

void ShowRoomGrid(bool active, bool full) {
  std::lock_guard lock(g_room_mutex);
  g_full_menu = full;
  g_room_visible = active;
}

// Play Now's Select Teams: where each controller sits (0 home, 1 away, 2 neutral), from the
// screen's own trace: "SideSelectManager::setControllerSide id side isconnected<id> <side> ..."
// and "Moving controller <id> from <a> to <b>" (a move to neutral logs only the second).
namespace {
std::atomic<int> g_pad_side[4] = {2, 2, 2, 2};
}
int ControllerSide(int id) { return id >= 0 && id < 4 ? g_pad_side[id].load() : 2; }

static void TrackControllerSide(std::string_view text) {
  constexpr std::string_view kSet = "setControllerSide id side isconnected", kMove = "oving controller ";
  if (auto at = text.find(kSet); at != std::string_view::npos) {
    int id = -1, side = -1;
    if (std::sscanf(std::string(text.substr(at + kSet.size())).c_str(), "%d %d", &id, &side) == 2 &&
        id >= 0 && id < 4 && side >= 0 && side <= 2)
      g_pad_side[id] = side;
  } else if (auto at = text.find(kMove); at != std::string_view::npos) {
    const std::string rest(text.substr(at + kMove.size()));
    const int id = std::atoi(rest.c_str());
    const auto to = rest.rfind(" to ");
    if (id >= 0 && id < 4 && to != std::string::npos) {
      const std::string where = rest.substr(to + 4);
      if (where.starts_with("neutral")) g_pad_side[id] = 2;
      else if (where.starts_with("away")) g_pad_side[id] = 1;
      else if (where.starts_with("home")) g_pad_side[id] = 0;
    }
  }
}

void OnAptTrace(std::string_view text) {
  if (text.find("ontroller") != std::string_view::npos) TrackControllerSide(text);
  constexpr std::string_view cursor = "[online.screens.rooms.RoomListScreen] refreshRoomDataList: roomIndex = ";
  if (text.starts_with(cursor)) {
    std::lock_guard lock(g_room_mutex);
    g_cursor = std::atoi(std::string(text.substr(cursor.size())).c_str());
  }
  if (text.starts_with("RSgrid:")) return RoomTrace(text.substr(7));
  constexpr std::string_view kUser = "GetUserByAdaptorData: user = ", kPosition = "NHLOTPUser::GetPosition: position: ",
                             kLock = "nPlayerLib::setPositionLock", kStart = "::OnStartGameSuccess";
  std::lock_guard lock(g_mutex);
  if (auto at = text.find(kUser); at != std::string_view::npos) {
    g_user = std::string(text.substr(at + kUser.size()));
    g_position = -1;
  } else if (auto at = text.find(kPosition); at != std::string_view::npos) {
    g_position = std::atoi(std::string(text.substr(at + kPosition.size())).c_str());
  } else if (text.find(kLock) != std::string_view::npos) {
    // With Club Rules off the position lists start with "Any" (match_rules.cpp), and the pick is the
    // row in that list: Any 0, C 1 ... G 6 (rig: C, LW and LD picks read 1, 3 and 5, and were played
    // at RW, RD and G). With Club Rules on there is no Any row and the pick is the position itself.
    const bool any_row = nhl::online::LobbySessionClubRules() == 0;
    const int position = any_row && g_position >= 0 ? g_position - 1 : g_position;
    if (!g_user.empty()) g_picks[g_user] = position;
    REXLOG_INFO("[lineup] pick: {} {} (row {}{})", g_user,
                position >= 0 && position < int(kEntries) ? kPositions[position] : "none", g_position,
                any_row ? ", Any first" : "");
    g_user.clear();
    g_position = -1;
  } else if (text.find(kStart) != std::string_view::npos) {
    g_picks.clear();
  }
}

}  // namespace nhl::online

// The team's starting goalie in the game data's own team block (what sub_82C35328(gd, team, 6, ...)
// copies into every team data: u32[gd + 4 x (31 + team)], its byte +38086). EASHL club teams start
// 18 or 19. 2026-11-21 lobby game (Club Rules on, no human in goal on team 1): that byte was 0 on
// three copies and 1 on the fourth; the match's team data took it, the copies split at the opening
// faceoff (sync-vote: slot 1 differs from record 6), and a G pick there was held to roster 0, a skater
// (the 2026-11-16 "picked G, played LW" report). Before the controller pass, on every copy, a
// starting goalie that is not 18 or 19 is set to 18. NHL_TEST_TEAM_GOALIE=<n> (rig): team 1's is set
// to n + the last number of the copy's NHL_ONLINE_IP first, a different wrong goalie on each copy,
// or with =<n> to n on every copy (=19: the team starts its second goalie, as some clubs do);
// NHL_HOLD_GOALIE=0 leaves it as it is.
static void HoldStartingGoalies(uint8_t *base, uint32_t gd, bool repair) {
  static const char *test = std::getenv("NHL_TEST_TEAM_GOALIE");
  for (uint32_t team = 0; team < 2; ++team) {
    const uint32_t data = REX_LOAD_U32(gd + 4 * (31 + team));
    if (!data || REX_LOAD_U32(gd + 4 * (34 + team)) < kTeamBytes) continue;
    if (team == 1 && test && *test) {
      const char *ip = std::getenv("NHL_ONLINE_IP");  // 127.0.0.<n> on the rigs' copies
      const char *last = ip ? std::strrchr(ip, '.') : nullptr;
      REX_STORE_U8(data + kLineOne[5], uint8_t(*test == '=' ? std::atoi(test + 1) : std::atoi(test) + (last ? std::atoi(last + 1) : 0)));
    }
    const int32_t goalie = int8_t(REX_LOAD_U8(data + kLineOne[5]));
    if (goalie == 18 || goalie == 19 || !repair) continue;
    REXLOG_WARN("[lineup] team {} starting goalie in the game data is roster {}: set to 18", team, goalie);
    REX_STORE_U8(data + kLineOne[5], 18);
  }
}

REX_EXTERN(__imp__sub_8313D6F0);
extern "C" REX_FUNC(sub_8313D6F0) {
  std::map<std::string, int> picks;
  {
    std::lock_guard lock(g_mutex);
    picks.swap(g_picks);
  }
  LogLineups(base, "start");
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (gd && nhl::online::TeamPlayGame()) {
    static const bool hold = [] { const char *v = std::getenv("NHL_HOLD_GOALIE"); return !v || *v != '0'; }();
    HoldStartingGoalies(base, gd, hold && Enabled());
  }
  const bool place = gd && Enabled() && nhl::online::LobbySessionClubRules() == 0 && !picks.empty();
  if (gd && (place || nhl::online::TeamPlayGame()))
    for (uint32_t team = 0; team < 2; ++team)
      if (const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team)) {
        const auto line = FirstLine(ctx, base, gd, team);
        std::string text;
        for (uint32_t e = 0; e < kEntries; ++e) text += fmt::format(" {} {}", kPositions[e], line[e]);
        REXLOG_INFO("[lineup] team {} first line from its team data:{}", team, text);
        if (place) Place(base, team, lineup, line, picks);
        else if (Enabled() && nhl::online::LobbySessionClubRules() == 1) PlaceClubRules(base, team, lineup);
      }
  LogLineupBytes(base, "controller pass");
  __imp__sub_8313D6F0(ctx, base);
}

// The lineups the match plays with, at its first faceoff (online/client/spectating/c1_capture.cpp).
namespace nhl::online {
void LogLineup(uint8_t *base, const char *why) {
  LogLineups(base, why);
  LogLineupBytes(base, why);
  // The match's own team data (u32 [0x83C1D610] + 38520 x team, sub_833B8EE0's base): its first
  // line once the match runs, to check the one read at the placement.
  if (const uint32_t teams = REX_LOAD_U32(0x83C1D610))
    for (uint32_t team = 0; team < 2; ++team) {
      std::string text;
      for (uint32_t e = 0; e < kEntries; ++e)
        text += fmt::format(" {} {}", kPositions[e], int8_t(REX_LOAD_U8(teams + team * kTeamBytes + kLineOne[e])));
      REXLOG_INFO("[lineup] {} team {} first line in the match's team data:{}", why, team, text);
    }
}

// This copy's player's position, for the live score: the first-line place of the player they are held
// to; nobody is held in Versus, HUT or Ranked. Held players can move between lines later in Team
// Play, so the first faceoff's answer stays for the match.
void NotePosition(uint8_t *base) {
  if (nhl::live_score::PositionKnown()) return;
  const uint32_t gd = REX_LOAD_U32(kGameData), teams = REX_LOAD_U32(0x83C1D610);
  if (!gd) return;
  for (uint32_t team = 0; team < 2; ++team)
    if (const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team))
      for (uint32_t e = 0; e < kEntries; ++e) {
        if (REX_LOAD_U32(lineup + e * kEntry) != 0) continue;  // 0: the local player
        const int32_t held = int32_t(REX_LOAD_U32(lineup + e * kEntry + kHeld));
        if (held < 0) return;
        std::array<int32_t, kEntries> line;
        for (uint32_t p = 0; p < kEntries; ++p)
          line[p] = teams ? int8_t(REX_LOAD_U8(teams + team * kTeamBytes + kLineOne[p])) : -1;
        for (uint32_t p = 0; p < kEntries; ++p)
          if (PositionPlayer(line, p) == held) return nhl::live_score::SetPosition(kPositions[p]);
        return;
      }
}

// Logs both lineups when a human's entry, owner or held player changed since the last call (the
// EASHL lobby exchange and CreatedPlayer apply, online/client/spectating/observer_alias.cpp, call it around the
// game's own code): which native step holds whom.
void LogLineupChange(uint8_t *base, const char *why) {
  static std::string last;
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (!gd) return;
  std::string now;
  for (uint32_t team = 0; team < 2; ++team)
    if (const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team)) now += Humans(base, lineup) + "|";
  std::lock_guard lock(g_mutex);
  if (now == last) return;
  last = now;
  LogLineups(base, why);
}
}  // namespace nhl::online

// The roster player a lineup position plays: sub_83147D20(_, position, team data) returns a byte of
// the team data, by position G 0 +38086, LD 1 +38048, RD 2 +38049, LW 3 +38036, C 4 +38037, RW 5
// +38038 (rig: G 18, LD 12, RD 13, LW 0, C 1, RW 2; player logs: G 18 or 19). The EASHL CreatedPlayer
// apply (sub_832170E0) holds each human to it, in the lineup (+0x28) and in the player object (+108,
// sub_8313DC90). A player who picked G in a Club Rules on session (2026-11-16 log) got 0 there, the
// LW's player: his team played six skaters and no goalie, on every copy. Why the team's G byte or
// his position was wrong is not known yet. A G lookup from there that is not a goalie (18, 19) now
// answers 18, the starting goalie, on every copy alike (the same lookup on the same data).
// NHL_TEST_GOALIE_LOOKUP=0 (rig): every G lookup from there answers 0 first, as in that log.
REX_EXTERN(__imp__sub_83147D20);
extern "C" REX_FUNC(sub_83147D20) {
  const uint32_t lr = uint32_t(ctx.lr), position = ctx.r4.u32, team = ctx.r5.u32;
  __imp__sub_83147D20(ctx, base);
  if (lr < 0x832170E0 || lr >= 0x83217878 || !team) return;  // only sub_832170E0's (0x832173C8, 0x832175A0)
  constexpr uint32_t kG = 0;
  constexpr const char *kLookupPositions[] = {"G", "LD", "RD", "LW", "C", "RW"};
  static const char *test = std::getenv("NHL_TEST_GOALIE_LOOKUP");
  const int32_t was = int32_t(ctx.r3.u32);
  if (position == kG && test && *test) ctx.r3.u64 = uint64_t(int64_t(std::atoi(test)));
  int32_t held = int32_t(ctx.r3.u32);
  if (position == kG && held != 18 && held != 19 && Enabled()) {
    REXLOG_WARN("[lineup] G looked up to roster {} (team data {:08X}): held to 18, the starting goalie", held, team);
    held = 18;
    ctx.r3.u64 = uint64_t(int64_t(held));
  }
  REXLOG_INFO("[lineup] position {} -> roster {}{} (team data {:08X}, from {:08X})",
              position < kEntries ? kLookupPositions[position] : "?", held,
              held != was ? fmt::format(" (was {})", was) : "", team, lr);
}

// EASHL CPU fill: the same CPU players on every copy.
//
// After the CreatedPlayer apply has put the humans' own players in, sub_832170E0 makes a CPU player
// for every roster place no human holds (0x832176CC-0x83217824, 20 places a team): sub_83214060
// draws its name, ratings and looks from the gameplay generator sub_8330C2C0 (state u32 0x83C875B4,
// AD+0xAC), then a free jersey number from the same generator. The generator is seeded just before,
// from the Blaze game's shared seed ('gsmp' vfn 0x28 -> sub_83403378; the server's seed is the game
// id), so every place's player depends on how many draws every earlier place made. Prod games 8541
// and 8542 (2026-12-16): a copy with one human more or less, or with the stream otherwise moved,
// got a different CPU player in every later place of both teams (the same names, shifted), so
// their heights and ratings differed and the copies parted at the opening faceoff. Now each place
// starts the generator from the game id, the team and the place: a place's CPU player no longer
// depends on the other places, so copies that agree on who is human at a place agree on its player.
// NHL_CPU_FILL_SEED=0 turns it off. NHL_TEST_CPU_FILL_SKEW=<slot> (rig): the copy in that player slot
// draws once more before the fill, as a moved stream would.
namespace {

constexpr uint32_t kGameplayLcg = 0x83C875B4;      // u32, sub_8330C2C0's state (AD+0xAC)
constexpr uint32_t kFillCreateReturn = 0x83217718;  // after sub_832170E0's bl sub_83214060
constexpr uint32_t kLocalSlotByte = 0x83D18BF1;

uint32_t FillMix(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return x;
}

bool FillSeedOn() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_CPU_FILL_SEED");
    return !v || !*v || std::strcmp(v, "0") != 0;
  }();
  return on;
}

}  // namespace

// The fill's seed: the Blaze game's shared seed, written to the gameplay generator (r3).
REX_EXTERN(__imp__sub_83403378);
extern "C" REX_FUNC(sub_83403378) {
  const uint32_t seed = ctx.r3.u32, lr = uint32_t(ctx.lr);
  __imp__sub_83403378(ctx, base);
  REXLOG_INFO("[cpu-fill] game seed {} (Blaze game {}, local slot {}, from {:08X})", seed, nhl::chat::GameId(),
              uint32_t(REX_LOAD_U8(kLocalSlotByte)), lr);
  static const char* skew = std::getenv("NHL_TEST_CPU_FILL_SKEW");
  if (skew && *skew && lr == 0x83217638 && std::atoi(skew) == int(REX_LOAD_U8(kLocalSlotByte))) {
    PPCContext c = ctx;
    c.r3.u64 = 100;
    sub_8330C2C0(c, base);
    REXLOG_WARN("[cpu-fill] test: one extra draw before the fill (NHL_TEST_CPU_FILL_SKEW)");
  }
}

REX_EXTERN(__imp__sub_83214060);
extern "C" REX_FUNC(sub_83214060) {
  const uint64_t game = nhl::chat::GameId();
  if (uint32_t(ctx.lr) == kFillCreateReturn && game && FillSeedOn()) {
    const uint32_t team = ctx.r27.u32, place = ctx.r31.u32;  // sub_832170E0's loop counters
    const uint32_t seed =
        FillMix(uint32_t(game) ^ FillMix(0x43505546u + team * 0x9E3779B9u + place * 0x85EBCA6Bu)) | 1u;
    REX_STORE_U32(kGameplayLcg, seed);
    if (place == 0 || team > 1 || place > 19)
      REXLOG_INFO("[cpu-fill] team {}: each CPU place seeded from game {}, the team and the place", team, game);
  }
  __imp__sub_83214060(ctx, base);
}
