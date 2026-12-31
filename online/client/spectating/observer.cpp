// Observer v1 role hooks (NHL_OBSERVER=1; spec 6.2, from a1-a2-observer-role and r8): the
// copy runs stock online setup without a slot of its own and plays the relay's input stream.
// Off, every hook only calls through. The diagnostic logs of spec 6.4 (roster order, SITCOM
// transitions, setup state 5) also run on every copy with NHL_PROBE=1.
//
// gd = *0x83BFE99C (the online game data: +0xA4 the local index, 1-based). setup = the
// GameInterfaceOnline setup object (r3 of sub_83216400 / sub_832169B8 / sub_83217878: +0x48
// local side, +0xA8 setup state, +0xAC inner state, +0xB0 inner-state-0 start time).

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/c1.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "online/client/spectating/team_records.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/spectating/observer_modes.h"  // G2
#include "online/client/diagnostics/probe.h"
#include "online/client/match/live_score.h"
#include "online/client/match/match_rules.h"
#include "online/client/match/forfeit.h"
#include "online/client/match/vote_kick.h"
#include "online/client/social/voice.h"
#include "shared/performance/pacing_priority.h"

REX_EXTERN(__imp__sub_83214580);
REX_EXTERN(__imp__sub_83147D98);
REX_EXTERN(__imp__sub_83148028);
REX_EXTERN(__imp__sub_82EC4120);
REX_EXTERN(__imp__sub_83142DB0);
REX_EXTERN(__imp__sub_8320FA60);
REX_EXTERN(__imp__sub_8320FD20);
REX_EXTERN(__imp__sub_832120B0);
REX_EXTERN(__imp__sub_83216E30);
REX_EXTERN(__imp__sub_832148F0);
REX_EXTERN(__imp__sub_8313A930);
REX_EXTERN(__imp__sub_83217878);
REX_EXTERN(__imp__sub_83216400);
REX_EXTERN(__imp__sub_83213168);
REX_EXTERN(__imp__sub_83213C88);
REX_EXTERN(__imp__sub_83210B60);
REX_EXTERN(__imp__sub_83210FB8);
REX_EXTERN(__imp__sub_8320F290);
REX_EXTERN(__imp__sub_831423A0);
REX_EXTERN(__imp__sub_8320F790);
REX_EXTERN(__imp__sub_83148310);
REX_EXTERN(__imp__sub_832169B8);
REX_EXTERN(__imp__sub_8320FAD0);
REX_EXTERN(__imp__sub_8320FBB8);
REX_EXTERN(__imp__sub_8320FDE8);
REX_EXTERN(__imp__sub_8331EBF8);
REX_EXTERN(__imp__sub_8331E750);
REX_EXTERN(__imp__sub_8313E798);
REX_EXTERN(__imp__sub_8313EA38);

void CamGateMatchStart();     // online/client/netplay/sim_camera_gate.cpp
void FightRulesStartMatch();  // online/client/match/fight_rules.cpp
void StoryBarrierMatchStart(uint8_t* base);  // online/client/netplay/story_barrier.cpp
REX_EXTERN(__imp__sub_8330C890);
REX_EXTERN(__imp__sub_8313D6C0);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C;  // u32: gd
constexpr uint32_t kLocalIndex = 0xA4;      // gd: 1-based local index (0 = not found)
constexpr uint32_t kNhlLocal = 0x83D18BEC;  // u32: NhlLocal (+0x1C4 + 8 x slot: own-flag valid byte)
constexpr uint32_t kLocalSlot = 0x83D18BF1;  // u8
constexpr uint32_t kOsdk = 0x83C19FDC;      // u32: 'osdk' receiver (+0x14 router)
// Router handlers, one per message type, at router+0x18: sub_83141C18 clears 12 (+0x18..+0x44);
// +0x48 is a time word and +0x4C the player count.
constexpr uint32_t kRouterTypes = 12;
constexpr uint32_t kMagnum = 0x83BC7410;    // u32: MagnumManager (+0, +4: the two blobs)
constexpr uint32_t kMagnumBlob = 0x61A80;
constexpr uint32_t kSitcom = 0x83C1D220;    // SitcomData: +0 state, +0x24 flags
constexpr int kTeamsWaitMs = 5000;          // a joiner before the first faceoff, for the players' two teams
constexpr uint32_t kPresentationReady = 0x01000000;
constexpr int64_t kSetupWindowMs = 180'000;
constexpr uint32_t kMaxHeld = 0x10000;


bool Logs() { return nhl::observer::On() || nhl::probe::g_on; }

int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Setup window: from the local-index lookup (comm creation, setup state 0) for 180 s.
std::atomic<int64_t> g_setup_start{0};
bool InSetupWindow() {
  const int64_t start = g_setup_start.load();
  // RequestLeave before the match: stop waiting, so the stock timeouts fail setup and it leaves.
  return start && SteadyMs() - start < kSetupWindowMs && !nhl::observer::LeaveRequested();
}

std::atomic<int32_t> g_filtered{-1};  // members the last '@'-filtered list kept

// PlayerSetups built by the last sub_83216400, by index: {setup, guest}.
thread_local bool t_building = false;
std::vector<std::pair<uint32_t, bool>> g_setups;
std::vector<uint32_t> g_player_setups;  // non-guest setups, by game index

bool g_magnum_ran = false;
std::atomic<bool> g_camera_logged{false};
std::atomic<bool> g_lobby_ready_sent{false};  // the first ParallelSync post went to the relay
bool g_past_first_sync = false;               // setup got to that post by itself (2-player games: PostLobbyReady)

// Held 'osdk' messages (game-data payloads), in arrival order (a1 finding 7).
std::deque<std::vector<uint8_t>> g_held;
uint32_t g_held_buf = 0;
bool g_draining = false;
uint64_t g_held_total = 0;

uint32_t VCall(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t offset) {
  const uint32_t fn = REX_LOAD_U32(REX_LOAD_U32(object) + offset);
  PPCContext c = ctx;
  c.r3.u64 = object;
  {
    PPCContext& ctx = c;  // REX_CALL_INDIRECT_FUNC calls with `ctx`
    REX_CALL_INDIRECT_FUNC(fn);
  }
  return c.r3.u32;
}

// The guest's millisecond clock, the one the setup timeouts compare with.
uint32_t GuestNowMs(PPCContext& ctx, uint8_t* base) {
  PPCContext c = ctx;
  sub_82E54D08(c, base);
  return VCall(ctx, base, c.r3.u32, 4);
}

// Setup state 5 runs the Magnum exchange only when (gd+4)+0x34 == 1 (sub_832129A0).
bool MagnumGate(uint8_t* base) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  const uint32_t g4 = gd ? REX_LOAD_U32(gd + 4) : 0;
  return g4 && REX_LOAD_U32(g4 + 0x34) == 1;
}

// A router message can be dispatched now: the router counts players (+0x4C > 0) and has a
// handler for its type (sub_8313D6C0 calls router+0x18+4 x type unchecked). Type 9 (Magnum
// chunks) also waits for this copy's own state-5 setup.
bool Deliverable(uint8_t* base, const std::vector<uint8_t>& msg) {
  const uint32_t osdk = REX_LOAD_U32(kOsdk);
  const uint32_t router = osdk ? REX_LOAD_U32(osdk + 0x14) : 0;
  if (!router || int8_t(REX_LOAD_U8(router + 0x4C)) <= 0) return false;
  const uint32_t type = msg[8];
  if (!REX_LOAD_U32(router + 0x18 + 4 * type)) return false;
  if (type != 1 && !g_past_first_sync && nhl::observer::PairComm(base)) return false;  // see PostLobbyReady
  return type != 9 || g_magnum_ran || !MagnumGate(base);
}

bool GameData(const std::vector<uint8_t>& m) {
  return m.size() >= 9 && std::memcmp(m.data(), "gamedata", 8) == 0;
}

// Stock posts length - 9 bytes (about 4 GB below 9, from stale tag bytes below 8) and indexes
// the router's handlers by the type byte. Honest senders (sub_8320F320) send 'gamedata', a
// registered type and the body.
bool Malformed(const std::vector<uint8_t>& m) {
  return m.size() < 9 || (GameData(m) && m[8] >= kRouterTypes);
}

// Players (not the observer): the same race at the start of every online game. Another
// copy's first match messages (the per-copy 653-byte one) can come in while this copy's
// router counts players but has no handler for the type yet; sub_8313D6C0 then calls
// through a null handler = "[FATAL] Call to invalid or unregistered function at guest
// address 0x00000000" (crash reports 2026-11-08: two players, 3 s after the Team Play
// lobby emptied, frame sub_8320F290 -> sub_8313D6C0). Such a message waits for its handler,
// the ones after it too (order kept); one that still has none after kPlayerHoldMs is dropped.
// A router that counts no players drops messages itself (stock), so they go straight in.
constexpr int64_t kPlayerHoldMs = 5000;
constexpr size_t kPlayerMaxHeld = 512;
int64_t g_player_front_since = 0;  // when the first held message started waiting
uint32_t g_player_held_osdk = 0;   // the 'osdk' receiver (one per game) they came in for

bool PlayerDeliverable(uint8_t* base, const std::vector<uint8_t>& msg) {
  const uint32_t osdk = REX_LOAD_U32(kOsdk);
  const uint32_t router = osdk ? REX_LOAD_U32(osdk + 0x14) : 0;
  if (!router || int8_t(REX_LOAD_U8(router + 0x4C)) <= 0) return true;
  const uint32_t handler = REX_LOAD_U32(router + 0x18 + 4 * uint32_t(msg[8]));
  const uint32_t vtable = handler ? REX_LOAD_U32(handler) : 0;
  return vtable && REX_LOAD_U32(vtable + 4);
}

void Deliver(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& msg) {
  if (!g_held_buf) g_held_buf = REX_KERNEL_MEMORY()->SystemHeapAlloc(kMaxHeld);
  if (!g_held_buf || msg.size() > kMaxHeld) {
    REXLOG_ERROR("[observer] held message of {} bytes dropped", msg.size());
    return;
  }
  std::memcpy(REX_RAW_ADDR(g_held_buf), msg.data(), msg.size());
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  c.r6.u64 = g_held_buf;
  c.r7.u64 = msg.size();
  __imp__sub_8320F290(c, base);
}

}  // namespace

namespace nhl::observer {

// A new game for the role (observer_session.cpp, at its start): nothing of the last one stays.
void ResetRole() {
  g_match_runs = false;
  g_setup_start.store(0);
  g_lobby_ready_sent.store(false);
  g_past_first_sync = false;
  g_filtered.store(-1);
  g_setups.clear();
  g_player_setups.clear();
  g_magnum_ran = false;
  g_camera_logged.store(false);
  g_held.clear();
  g_held_total = 0;
  g_draining = false;
  // G2 state is per game too: the full-lobby alias and the Versus/HUT pair rules.
  SetAliased(false);
  ResetPair();
}

}  // namespace nhl::observer

using nhl::observer::On;

// sub_83147D98(game, out): the '@'-filtered member list (out+8, count at out+0x14).
extern "C" REX_FUNC(sub_83147D98) {
  const uint32_t out = ctx.r4.u32;
  __imp__sub_83147D98(ctx, base);
  if (On()) g_filtered.store(int32_t(REX_LOAD_U32(out + 0x14)));
}

// Local index: the observer is not in the filtered list, so it takes N+1 (spec 6.2).
extern "C" REX_FUNC(sub_83214580) {
  if (!On()) return __imp__sub_83214580(ctx, base);
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (gd && REX_LOAD_U32(gd + kLocalIndex) == 0 && !InSetupWindow()) g_setup_start.store(SteadyMs());
  nhl::observer::TakeGameMode(base);
  g_filtered.store(-1);
  __imp__sub_83214580(ctx, base);
  if (!gd || REX_LOAD_U32(gd + kLocalIndex) != 0) return;
  const int32_t n = g_filtered.load();
  if (n < 0) return;  // no game yet: the stock path decides
  // G2 (A2-12): a full lobby has no free index; 12 aliases player 12's (observer_alias.cpp).
  if (n > 12) return nhl::observer::Abort("more than 12 players");
  nhl::observer::SetAliased(n == 12);
  const uint32_t p = n == 12 ? 12 : uint32_t(n + 1);
  REX_STORE_U32(gd + kLocalIndex, p);
  REXLOG_INFO("[observer] {} players: local index {}", n, p);
}

// ConnectionWaiter: nobody hears the observer's index broadcast, so it is done at once.
extern "C" REX_FUNC(sub_83148028) {
  if (!On()) return __imp__sub_83148028(ctx, base);
  ctx.r3.u64 = 1;
}

// 'osdk' send list enqueue: the observer sends nothing (callers free their own message).
extern "C" REX_FUNC(sub_83142DB0) {
  if (!On()) __imp__sub_83142DB0(ctx, base);
}

// ParallelSync post: no own count, and no send but the first. That one (PS+0x34 router,
// message type 8, the id) tells the relay this copy's lobby streams are up: the relay drops it
// and only then replays the pre-match lobby, which arriving any earlier was lost.
static void PostLobbyReady(PPCContext& ctx, uint8_t* base) {
  if (g_lobby_ready_sent.exchange(true)) return;
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;  // a frame of our own: id at +0x50, message at +0x58
  const uint32_t sp = c.r1.u32;
  REX_STORE_U32(sp, ctx.r1.u32);
  REX_STORE_U8(sp + 0x50, uint8_t(ctx.r4.u32));
  c.r3.u64 = sp + 0x58;
  c.r4.u64 = 8;
  c.r5.u64 = 1;
  c.r6.u64 = sp + 0x50;
  sub_831458B0(c, base);
  c.r3.u64 = REX_LOAD_U32(ctx.r3.u32 + 0x34);
  c.r4.u64 = sp + 0x58;
  __imp__sub_83142DB0(c, base);  // past the observer's send hook
  c.r3.u64 = sp + 0x58;
  sub_83145990(c, base);
  REXLOG_INFO("[observer] lobby streams up: told the relay (ParallelSync {} post)", ctx.r4.u32);
}
extern "C" REX_FUNC(sub_8320FA60) {
  if (!On()) return __imp__sub_8320FA60(ctx, base);
  g_past_first_sync = true;
  PostLobbyReady(ctx, base);
}

// TurnChooser done: no send and no own increment.
extern "C" REX_FUNC(sub_8320FD20) {
  if (!On()) __imp__sub_8320FD20(ctx, base);
}

// GameInterface interceptor: no lineup/GameTeam/settings send or local copy. A joiner that took a
// position is a player (midjoin): its pause-menu lineup and strategy changes go out like one's,
// through its promoted relay connection (documentation/online/mid-match-join.md).
extern "C" REX_FUNC(sub_832120B0) {
  if (!On() || nhl::midjoin::Playing()) __imp__sub_832120B0(ctx, base);
}

// Local GameTeam build (setup state 3, inner 2; caller ignores r3): copies this copy's own team
// out of gd (sub_82C35328: gd+0x7C + 4 x side) into a "GameTeam" buffer and publishes it. An
// observer has no team: the pointer is null and memcpy faulted reading guest 0x10000.
extern "C" REX_FUNC(sub_832148F0) {
  if (!On()) __imp__sub_832148F0(ctx, base);
}

// CreatedPlayer build (club state 4): no record, no id-3 post.
extern "C" REX_FUNC(sub_83216E30) {
  if (!On()) __imp__sub_83216E30(ctx, base);
}

// Input driver: no build, send, direct push or checker. After the end-of-match switch the
// feeder pushes empty records here instead (FeedIdle).
extern "C" REX_FUNC(sub_8313A930) {
  if (!On() || nhl::midjoin::Playing()) return __imp__sub_8313A930(ctx, base);
  nhl::observer::FeedIdle(ctx, base);
}

// Setup state 3; on completion it calls SetLocalSlot(gd+0xA4 - 1) and moves to state 4.
// Clearing the own-flag valid byte then keeps the observer's own flags out of every record.
extern "C" REX_FUNC(sub_83217878) {
  const uint32_t setup = ctx.r3.u32;
  __imp__sub_83217878(ctx, base);
  if (REX_LOAD_U32(setup + 0xA8) != 4) return;
  if (!On()) return nhl::observer::SendMatchTeams(base);
  const uint32_t local = REX_LOAD_U32(kNhlLocal);
  const uint32_t slot = REX_LOAD_U8(kLocalSlot);
  if (local && slot < 12) REX_STORE_U8(local + 0x1C4 + 8 * slot, 0);
  // Before the match loads its players' names and faces; what comes later than this counts at StartMatch.
  nhl::observer::TakeTeamRecords(base, "match setup");
}

// PlayerSetup builder; each setup comes from sub_83213168 (r7: guest).
extern "C" REX_FUNC(sub_83213168) {
  const bool guest = ctx.r7.u32 != 0;
  __imp__sub_83213168(ctx, base);
  if (t_building) g_setups.push_back({ctx.r3.u32, guest});
}

// NHL_TEST_JOIN_OPENING=1 (rig): this copy sets its match up as one that joins before the first faceoff, with no
// checkpoint yet.
static bool OpeningTest() {
  static const bool on = [] { const char* v = std::getenv("NHL_TEST_JOIN_OPENING"); return v && *v == '1'; }();
  return on;
}

extern "C" REX_FUNC(sub_83216400) {
  const uint32_t setup = ctx.r3.u32;
  if (!On()) {
    // Versus and HUT matches are watched, too (HUT's and GM Connected's players: team_records.cpp).
    const uint32_t mode = nhl::online::OnlineGameMode();
    if (nhl::online::TeamPlayGame() || mode == 1 || mode == 6) nhl::midjoin::NoteMatchTeams();
  } else if (const auto first = OpeningTest() ? std::nullopt : nhl::c1::Parse(nhl::observer::NewestSnap())) {
    nhl::midjoin::TakeMatchTeams(ctx, base, first->teams);
  } else if (const auto teams = nhl::observer::StreamMatchTeams(kTeamsWaitMs); teams.set) {
    nhl::midjoin::TakeMatchTeams(ctx, base, teams);  // joined before the first faceoff
  } else {
    REXLOG_WARN("[teams] no checkpoint yet and no teams from the players: this copy keeps the two teams it has");
  }
  g_setups.clear();
  t_building = true;
  __imp__sub_83216400(ctx, base);
  t_building = false;
  // The pinned '_GI' "1" is side 0; without it the local side stays -1 (a1 finding 8).
  if (On()) REX_STORE_U32(setup + 0x48, 0);
  if (g_setups.empty()) return;  // the list was already built
  {
    // Voice chat in EASHL is team only (online/client/social/voice.h): this copy's side, and every player's.
    std::string sides;
    for (const auto& [s, guest] : g_setups)
      sides += fmt::format(" {:016x}:{}", REX_LOAD_U64(s + 0xC8), int32_t(REX_LOAD_U32(s + 0x54)));
    const int32_t local = int32_t(REX_LOAD_U32(setup + 0x48));
    REXLOG_INFO("[voice] match setup: local side {}, players{}", local, sides);
    // The website's and launcher's who-plays-who; a mid-match joiner's comes with its position (JoinerStart).
    nhl::live_score::SetSide(On() ? -1 : local);
    if (!On()) {
      nhl::voice::SetSide(local);
      nhl::vote_kick::SetSide(local);  // vote kick stays inside a team
      nhl::forfeit::SetSide(local);    // a forfeit vote too
    }
  }
  if (Logs()) {
    // PlayerSetup: +0x54 side, +0xC8 64-bit member id (D3: the order must match every copy's).
    std::string line;
    for (size_t i = 0; i < g_setups.size(); ++i) {
      const uint32_t s = g_setups[i].first;
      line += fmt::format(" {}:{:016x}/side {}{}", i, REX_LOAD_U64(s + 0xC8), int32_t(REX_LOAD_U32(s + 0x54)),
                          g_setups[i].second ? "/guest" : "");
    }
    REXLOG_INFO("[observer] player setups:{}", line);
  }
  g_player_setups.clear();
  for (const auto& [s, guest] : g_setups)
    if (!guest) g_player_setups.push_back(s);
}

// Multi comm setup: the ConnApi-to-game-index table at comm+0xC60 (12 x {u32 index, u8 active}).
extern "C" REX_FUNC(sub_83213C88) {
  const uint32_t comm = ctx.r3.u32;
  __imp__sub_83213C88(ctx, base);
  if (!Logs()) return;
  std::array<int32_t, 12> map;
  std::string line;
  for (uint32_t i = 0; i < 12; ++i) {
    const bool active = REX_LOAD_U8(comm + 0xC60 + 8 * i + 4) != 0;
    const int32_t index = int32_t(REX_LOAD_U32(comm + 0xC60 + 8 * i));
    map[i] = active ? index : -1;
    if (active) line += fmt::format(" {}->{}", i, index);
  }
  REXLOG_INFO("[observer] ConnApi -> game index:{}", line);
  nhl::observer::SetSlotMap(map);
}

// Multi comm receive: the observer gets no CombinedInputs, and without this every poll
// would post drops of every player before StartMatch (r8 finding 2). The feeder replaces it.
extern "C" REX_FUNC(sub_83210B60) {
  nhl::midjoin::BeforeReceive(base, ctx.r3.u32);
  if (!On() || nhl::midjoin::Playing()) __imp__sub_83210B60(ctx, base);
}

// 2-player comm link-down (Versus/HUT): stock posts type-6 drops for slots 0 and 1
// (0x83210FF4-0x83211020), which would end the observer's match when only its own DirtySDK
// link to the relay died. Its drops come from the relay stream instead, so the whole handler
// is skipped, link cleanup included (HYPOTHESIS: nothing after StartMatch needs that link but
// lobby messages, which then stop).
extern "C" REX_FUNC(sub_83210FB8) {
  if (!On()) return __imp__sub_83210FB8(ctx, base);
  REXLOG_WARN("[observer] the relay link is down: no drops posted, the stream decides");
}

// 'osdk' receive (r6 = payload, r7 = length), on every copy: a malformed message is dropped. A
// message that would hit a missing handler, and every message after it, waits for the pump
// (a1 finding 7).
extern "C" REX_FUNC(sub_8320F290) {
  std::vector<uint8_t> msg(REX_RAW_ADDR(ctx.r6.u32), REX_RAW_ADDR(ctx.r6.u32) + ctx.r7.u32);
  if (Malformed(msg)) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 20) REXLOG_WARN("[lobby-msg] malformed {}-byte message dropped", msg.size());
    return;
  }
  if (g_draining) return __imp__sub_8320F290(ctx, base);
  if (!On()) {
    if (!GameData(msg) || (g_held.empty() && PlayerDeliverable(base, msg))) return __imp__sub_8320F290(ctx, base);
    if (g_held.size() >= kPlayerMaxHeld) {
      REXLOG_WARN("[lobby-msg] {} messages already waiting: type {} dropped", g_held.size(), msg[8]);
      return;
    }
    if (g_held.empty()) {
      g_player_front_since = SteadyMs();
      g_player_held_osdk = REX_LOAD_U32(kOsdk);
      REXLOG_INFO("[lobby-msg] type {} has no handler yet: held until it has one", msg[8]);
    }
    ++g_held_total;
    g_held.push_back(std::move(msg));
    return;
  }
  if (!GameData(msg) || (g_held.empty() && Deliverable(base, msg))) return __imp__sub_8320F290(ctx, base);
  if (g_held.empty() || g_held_total % 50 == 0)
    REXLOG_INFO("[observer] holding message type {} ({} held so far)", msg[8], g_held_total + 1);
  ++g_held_total;
  g_held.push_back(std::move(msg));
}

namespace nhl::observer {

// C3b: the stream's lobby messages take the same path as DirtySDK's. sub_8320F290 reads only
// r6/r7 (the payload and its length) and posts with slot 0 whoever sent it, so the sender slot
// needs no mapping. HYPOTHESIS: the relay's forwarded LobbyMessage payload is exactly that
// r6/r7 buffer ("gamedata" + router type + body), with no further framing; and the feeder runs
// on the same thread as the net pump (both are P5 / after-tick work on the sim thread).
void InjectLobby(std::vector<uint8_t> msg) {
  if (Malformed(msg)) {
    REXLOG_WARN("[observer] malformed {}-byte lobby message from the stream dropped", msg.size());
    return;
  }
  if (!GameData(msg)) REXLOG_WARN("[observer] stream lobby message without the 'gamedata' tag (type {})", msg[8]);
  ++g_held_total;
  g_held.push_back(std::move(msg));
}

}  // namespace nhl::observer

// Net pump: after it, deliver held messages in order while they can be.
extern "C" REX_FUNC(sub_831423A0) {
  __imp__sub_831423A0(ctx, base);
  if (g_draining || g_held.empty()) return;
  if (!On()) {
    // Their game ended (the comm's teardown clears the receiver): none belongs to the next one.
    if (REX_LOAD_U32(kOsdk) != g_player_held_osdk) {
      REXLOG_WARN("[lobby-msg] game left: {} held message(s) dropped", g_held.size());
      g_held.clear();
      return;
    }
    g_draining = true;
    size_t delivered = 0;
    while (!g_held.empty()) {
      if (!PlayerDeliverable(base, g_held.front())) {
        if (SteadyMs() - g_player_front_since < kPlayerHoldMs) break;
        REXLOG_WARN("[lobby-msg] type {} still has no handler after {} ms: dropped", g_held.front()[8],
                    kPlayerHoldMs);
        g_held.pop_front();
      } else {
        Deliver(ctx, base, g_held.front());
        g_held.pop_front();
        ++delivered;
      }
      g_player_front_since = SteadyMs();
    }
    if (delivered) REXLOG_INFO("[lobby-msg] {} held message(s) delivered, {} still waiting", delivered, g_held.size());
    g_draining = false;
    return;
  }
  g_draining = true;
  // A 2-player game's first setup step needs the type 1 message, which the match settings (type 0) can
  // come ahead of: they stay held until the step after, so it passes them.
  if (!g_past_first_sync && nhl::observer::PairComm(base)) {
    const auto first = std::find_if(g_held.begin(), g_held.end(), [](const auto& m) { return m[8] == 1; });
    if (first != g_held.end() && Deliverable(base, *first)) {
      const std::vector<uint8_t> msg = std::move(*first);
      g_held.erase(first);
      Deliver(ctx, base, msg);
      REXLOG_INFO("[observer] the players' first message delivered ahead of {} held", g_held.size());
    }
  }
  while (!g_held.empty() && Deliverable(base, g_held.front())) {
    Deliver(ctx, base, g_held.front());
    g_held.pop_front();
  }
  g_draining = false;
}

// Setup state 5, Magnum exchange: logged on every copy. On the observer both blobs start
// empty, so each holds only what the players send (a1 finding 8).
extern "C" REX_FUNC(sub_8320F790) {
  __imp__sub_8320F790(ctx, base);
  if (Logs()) REXLOG_INFO("[observer] setup state 5 (Magnum exchange) ran");
  if (!On()) return;
  const uint32_t mgr = REX_LOAD_U32(kMagnum);
  for (uint32_t k = 0; k < 2 && mgr; ++k)
    if (const uint32_t blob = REX_LOAD_U32(mgr + 4 * k)) std::memset(REX_RAW_ADDR(blob), 0, kMagnumBlob);
  g_magnum_ran = true;
}

// Magnum receive buffer (r4 kind, r5 sender's game index): stock picks "the side other than
// mine"; the observer has no side of its own, so it takes the sender's.
extern "C" REX_FUNC(sub_83148310) {
  const uint32_t index = ctx.r5.u32;
  if (!On() || ctx.r4.u32 != 0 || index >= g_player_setups.size()) {
    if (On() && ctx.r4.u32 == 0) REXLOG_WARN("[observer] Magnum chunk from unknown index {}", index);
    return __imp__sub_83148310(ctx, base);
  }
  const uint32_t side = REX_LOAD_U32(g_player_setups[index] + 0x54);
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (side > 1 || !gd) return __imp__sub_83148310(ctx, base);
  const uint32_t team = REX_LOAD_U32(gd + 0x7C + 4 * side);
  REX_STORE_U32(ctx.r3.u32 + 16 * index + 4, REX_LOAD_U32(team + 0x9668));
}

// Setup timeouts (spec 6.2): within the setup window the observer keeps waiting, since its
// clock starts when it arrives, not when the players do. After it, the stock timeout fails
// setup (state 9) and the observer leaves by the stock path.
extern "C" REX_FUNC(sub_832169B8) {
  const uint32_t setup = ctx.r3.u32;
  if (On() && InSetupWindow() && REX_LOAD_U32(setup + 0xAC) == 0)
    REX_STORE_U32(setup + 0xB0, GuestNowMs(ctx, base));
  __imp__sub_832169B8(ctx, base);
  // A 2-player game (Versus, HUT) waits in inner state 0 for the other player's first message (type 1:
  // setup+0x43, sub_83215620), before any ParallelSync post. A spectator's comes with the relay's replay
  // of the lobby, which that post asks for: it sat on the loading screen for good (run vs0). So it asks
  // once its player list is built (setup+0x42); what the later states read waits for them (Deliverable).
  if (On() && REX_LOAD_U32(setup + 0xAC) == 0 && REX_LOAD_U8(setup + 0x42) && !g_lobby_ready_sent.load() &&
      nhl::observer::PairComm(base)) {
    PPCContext c = ctx;
    c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;
    REX_STORE_U32(c.r1.u32, ctx.r1.u32);
    c.r3.u64 = REX_LOAD_U32(setup + 0xB8);
    c.r4.u64 = 0;
    PostLobbyReady(c, base);
  }
  // Setup progress, on change: where a late observer's setup stops.
  static uint64_t last = ~0ull;
  const uint64_t now = uint64_t(REX_LOAD_U32(setup + 0xA8)) << 32 | REX_LOAD_U32(setup + 0xAC);
  if (On() && now != last) {
    last = now;
    REXLOG_INFO("[observer] setup state {} inner {}", int32_t(now >> 32), int32_t(now));
  }
}

// ParallelSync blocking wait (r3 PS, r4 id): 1 done, 2 timed out (15 s from its own entry).
extern "C" REX_FUNC(sub_8320FAD0) {
  const PPCContext entry = ctx;
  __imp__sub_8320FAD0(ctx, base);
  while (On() && ctx.r3.u32 == 2 && InSetupWindow()) {
    REXLOG_INFO("[observer] ParallelSync {} timed out, waiting again", entry.r4.u32);
    ctx = entry;
    __imp__sub_8320FAD0(ctx, base);
  }
  if (On()) REXLOG_INFO("[observer] ParallelSync {} wait: {}", entry.r4.u32, ctx.r3.u32);
}

// ParallelSync poll: 0 waiting, 1 done, 2 timed out (it then restarts its own clock).
extern "C" REX_FUNC(sub_8320FBB8) {
  __imp__sub_8320FBB8(ctx, base);
  if (On() && ctx.r3.u32 == 2 && InSetupWindow()) ctx.r3.u64 = 0;
}

// TurnChooser: 1 when the 10 s turn wait is over.
extern "C" REX_FUNC(sub_8320FDE8) {
  __imp__sub_8320FDE8(ctx, base);
  if (On() && ctx.r3.u32 == 1 && InSetupWindow()) ctx.r3.u64 = 0;
}

// Is `name` (r4) the signed-in user? OSDK's ulcl vfn 0x1C, which the game's local-member lookup
// (sub_82E77958, game vfn 0x40) asks of every roster entry. A C8 spectator's own entry is '@' +
// its gamertag (GameManager.cs Spectate) while it is signed in as the gamertag, so no entry was
// local and the first peer-connected event called through null (run watch-4). Blaze refuses
// sign-ins that start with '@', so '@' + this user's name is only ever its own spectator entry.
extern "C" REX_FUNC(sub_82EC4120) {
  const uint32_t self = ctx.r3.u32, name = ctx.r4.u32;
  __imp__sub_82EC4120(ctx, base);
  if ((ctx.r3.u32 & 0xFF) || !On() || !name || REX_LOAD_U8(name) != '@') return;
  ctx.r3.u64 = self;
  ctx.r4.u64 = name + 1;
  __imp__sub_82EC4120(ctx, base);
}

// STORYTELLER / PRE_FACEOFF enter: the presentation-ready latch, so the observer (which never
// requests the stoppage skip) is never later than the players into SYNCHING (f5 finding 6).
static void PresentationReady(uint8_t* base) {
  REX_STORE_U32(kSitcom + 0x24, REX_LOAD_U32(kSitcom + 0x24) | kPresentationReady);
}
extern "C" REX_FUNC(sub_8331EBF8) {
  __imp__sub_8331EBF8(ctx, base);
  if (On()) PresentationReady(base);
}
extern "C" REX_FUNC(sub_8331E750) {
  __imp__sub_8331E750(ctx, base);
  if (On()) PresentationReady(base);
}

// StartMatch prep: the feeder starts from a clean state.
extern "C" REX_FUNC(sub_8313E798) {
  g_camera_logged.store(false);
  nhl::midjoin::Reset();
  nhl::det::SimRngStartMatch();
  CamGateMatchStart();
  FightRulesStartMatch();
  StoryBarrierMatchStart(base);
  if (On()) {
    nhl::observer::ResetFeed();
    nhl::observer::OnStartMatch();
    // Another match than the players' would run here: better none.
    if (!nhl::observer::TakeTeamRecords(base, "match start")) nhl::observer::RequestLeave();
  }
  nhl::observer::SendTeamRecords(base);
  __imp__sub_8313E798(ctx, base);
}

// Stock merge (r3 QueueManager): replaced by the feeder.
extern "C" REX_FUNC(sub_8313EA38) {
  if (!On()) return __imp__sub_8313EA38(ctx, base);
  nhl::observer::FeedMerge(ctx, base, ctx.r3.u32);
}

// SITCOM state setter (r3 new state). 3/4/5 = faceoff, live play, goal celebration: a match is live.
extern "C" REX_FUNC(sub_8330C890) {
  const uint32_t next_state = ctx.r3.u32;
  rex_note_match_live(next_state == 3 || next_state == 4 || next_state == 5);
  if (Logs())
    REXLOG_INFO("[observer] SITCOM {} -> {} at index {}", int32_t(REX_LOAD_U32(kSitcom)), int32_t(next_state),
                nhl::probe::StreamIndex());
  __imp__sub_8330C890(ctx, base);
}

namespace nhl::observer {

void NoteCamera(uint32_t id, bool camgate) {
  if (!On() || g_camera_logged.exchange(true)) return;  // once per match
  REXLOG_INFO("[observer] requested camera {}", id);
  if (!camgate && (id == 5 || id == 0xB))
    REXLOG_WARN("[observer] camera {} without NHL_DET_CAMGATE=1: the pre-faceoff cut-in will differ", id);
}

}  // namespace nhl::observer

// Router dispatch sub_8313D6C0(router, message): when the router counts players (+0x4C > 0) it
// tail-calls handler[type]->vfunc 4 with no check. A message whose handler is missing or torn
// down, or whose type is past the table (local posts included, not only the 'osdk' receive
// above), is dropped instead of calling guest address 0 or a router field.
extern "C" REX_FUNC(sub_8313D6C0) {
  const uint32_t router = ctx.r3.u32;
  if (router && ctx.r4.u32 && int8_t(REX_LOAD_U8(router + 0x4C)) > 0) {
    const uint32_t type = REX_LOAD_U32(ctx.r4.u32);
    const uint32_t handler = type < kRouterTypes ? REX_LOAD_U32(router + 0x18 + 4 * type) : 0;
    const uint32_t vtable = handler ? REX_LOAD_U32(handler) : 0;
    if (!vtable || !REX_LOAD_U32(vtable + 4)) {
      static std::atomic<int> logged{0};
      if (logged.fetch_add(1) < 20) REXLOG_WARN("[lobby-msg] router message type {} has no handler: dropped", type);
      return;
    }
  }
  __imp__sub_8313D6C0(ctx, base);
}
