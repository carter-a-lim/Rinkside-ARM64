// Joining a match in progress, the game's side (documentation/online/mid-match-join.md).
//
// A player who takes a position watches the match as a spectator (src/online/observer*) until
// the relay, at a faceoff, makes their game's connection the player's in a free relay slot. From
// then on every copy must give the new slot a place in the merged input records on the same
// record, and the position's skater to its controller:
// - Players' copies. The comm's row for the relay slot (comm+0xC60) names the next game index,
//   so the slot's inputs reach the QueueManager handler. The handler drops what comes for a slot
//   that is not live, until its first real input: then the game's own "add a slot"
//   (sub_8313AA50: the slot's queue, QM+0x44 + 1) runs, the queue gets one blank record for each
//   earlier tick the other queues still hold (the merge pairs the queues' heads, so the first
//   input must sit as deep as its own tick's inputs do), and the input goes through.
// - Spectators' copies (the joiner's too) do the same in their feeder (observer_feed.cpp), where
//   a frame is a whole tick: FeedAdmit.
// - Every copy: the first staged record whose flag entry for the slot is valid gives the
//   position's lineup entry to the slot (sub_82C37508, type 5, the drop's own write) and runs the
//   setup's controller pass (sub_8313D6F0), which makes the owner's controller.
// - The joiner's copy, from the first relay tick that lists its slot (JoinerStart): it adds its
//   own slot (its input builder pushes to that queue), turns its own flags back on, and the
//   observer role lets its input driver and comm receive run (Playing). It still plays every
//   slot's input, its own too, from the relay's stream.
//
// Who joins where reaches every copy ahead of time. Today only the rig's way exists:
//   NHL_TEST_JOIN=<team>:<lineup entry>:<gamertag>   on every copy; the copy whose
//   NHL_PROFILE_NAME is the gamertag is the joiner
#include "online/client/match/live_score.h"
#include "online/client/match/match_rules.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/social/chat.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/midjoin_pro.h"
#include "shared/gameplay/skater_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/c1.h"
#include "online/client/spectating/observer.h"
#include "online/client/spectating/observer_modes.h"
#include "online/client/diagnostics/probe.h"

REX_EXTERN(__imp__sub_8313E540);
REX_EXTERN(__imp__sub_8360E7D8);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C;     // u32: gd (+0x68 / +0x6C the lineups)
constexpr uint32_t kFacade = 0x83C175CC;       // u32: the 'OnlineGame' facade (+0x10 QueueManager)
constexpr uint32_t kInputSystem = 0x83D18BE8;  // u32: NHLInputSystem (+0x14: 12 x {u32 flags, u8 valid})
constexpr uint32_t kNhlLocal = 0x83D18BEC;     // u32: NhlLocal (+0x1C4 + 8 x slot: own-flag valid byte)
constexpr uint32_t kLocalSlot = 0x83D18BF1;    // u8
constexpr uint32_t kSession = 0x83B6DCFC, kLocalSide = 108;  // u32: the online session (+108 this copy's side)
constexpr uint32_t kQmCount = 0x44, kQmQueues = 8, kQmSlots = 0x4C;
constexpr uint32_t kCommRows = 0xC60, kCommStarted = 3264;
constexpr uint32_t kCommSaved = 304, kCommSavedSize = 260;  // the comm: a relay slot's last input's length
// NHL_TEST_SLOTS=<n> (rigs, with the relay's NHL_DEDICATED_TEST_SLOTS): a match has n slots, so a small
// lobby is full and a leaver's slot is given again as in a lobby of 12.
const uint32_t kSlots = [] {
  const char* v = std::getenv("NHL_TEST_SLOTS");
  const int n = v ? std::atoi(v) : 0;
  return n > 0 && n < 12 ? uint32_t(n) : 12u;
}();
constexpr uint32_t kEntry = 48, kLineup = 292, kRecord = 0xFC;
// Lineup entry +0x1D: its human's id on this copy, which picks the arrow's colour (sub_8351C178 puts it
// in the arrow list each input step) and the gamertag drawn over them (midjoin_tags.cpp). The side select
// gives a teammate the entry, an opponent the entry + 6 (78 matches' lineups).
constexpr uint32_t kEntryId = 0x1D;

struct Join {
  bool set = false, self = false;
  uint32_t team = 0, entry = 0;
  std::string name;
  std::string text;  // as announced
};

// "<team>:<lineup entry>:<gamertag>" (RSJOIN, NHL_TEST_JOIN); anything else is nobody.
Join Parse(const std::string& v) {
  Join j;
  j.text = v;
  unsigned team = 0, entry = 0;
  char name[17] = {};
  if (std::sscanf(v.c_str(), "%u:%u:%16[^\n]", &team, &entry, name) == 3 && team < 2 && entry < 6) {
    j.set = true;
    j.team = team;
    j.entry = entry;
    j.name = name;
    const char* self = std::getenv("NHL_PROFILE_NAME");
    j.self = self && j.name == self;
  }
  return j;
}

const char* const g_env_join = std::getenv("NHL_TEST_JOIN");  // rigs: overrides RSJOIN
std::mutex g_announced_mutex;
std::string g_announced;  // under the mutex: the latest RSJOIN

// Sim / game thread (one thread: the net pump runs on the sim thread).
Join g_join = Parse(g_env_join ? g_env_join : "");
bool g_ready_sent = false;  // the joiner's copy told the relay it is live
std::atomic<bool> g_seat_asked{false};  // SeatAsked, for OnFeed
uint32_t g_count_floor = 0;  // a player's copy: DirtySDK's player count this match's joiners need (BeforeReceive)
uint32_t g_comm = 0;      // the multi comm (sub_83210B60's r3)
bool g_row_set = false;   // a player's copy: the comm row for the relay slot is ours
uint32_t g_row = 0;     // that row (the relay slot)
int32_t g_slot = -1;      // the new slot's game index, once it is live in this copy's merge
int32_t g_unowned = -1;  // the last slot this copy admitted without knowing whose it is (NoteOther)
bool g_given = false;     // the lineup entry is the slot's
std::atomic<bool> g_any_joined{false};
std::atomic<int> g_team_humans[2] = {0, 0};  // TeamHumans, from the feed (sim thread)
std::mutex g_names_mutex;
std::array<std::string, 12> g_seat_names;  // SeatNames, under g_names_mutex
// The joiner's copy took its position at this steady-clock ms.
std::atomic<int64_t> g_given_ms{0};
bool g_leftover_cleared = false;  // sim thread
// The joiner's copy: stagings since its own hand-over, -1 before. Apart from g_given and g_after_give,
// which the next RSJOIN clears (Adopt): Blaze can send it in the same instant as the hand-over, and the
// leftover screen was then never closed (run w2, seen by a player: Coach Feedback over half the screen).
int32_t g_own_after = -1;
std::atomic<int64_t> g_leftover_ms{0};  // the joiner's copy had a leftover screen at its first staging
std::atomic<bool> g_screen_up{false};   // an intermission or pause screen covers this copy (OnAptTrace)
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}  // a joiner entered this match (any copy; reset per match)
std::atomic<int64_t> g_go_ms{0};     // the match told this copy to come in (SetupChecked)
std::atomic<int64_t> g_checks_ms{0};  // its side select screen's checks: 0 not begun, -1 under way, else their end
std::atomic<int64_t> g_menu_change_ms{0};  // MenusReady: the last change's end, -1 while one is under way
std::atomic<bool> g_menus_up{false};       // the menus came up once since the game started
std::atomic<uint32_t> g_menus_shown{0};   // MenusShown
std::atomic<bool> g_playing{false};  // the joiner's copy: in (read by the render and input threads too)
std::atomic<int> g_own_team{-1};     // the joiner's copy, once in: its team (the arrows, render thread)
int32_t g_frozen = -1;    // the joiner's copy: its own slot until its own input comes (the merge does without it)
uint32_t g_epoch = 0;     // FeedEpoch
int32_t g_after_give = -1;  // stagings since the hand-over (the controller dump)
int32_t g_repeat_roster = -1;  // RepeatHandOvers: the skater the players' copies gave (Give)
bool g_repeat_quiet = false;   // a hand-over this copy makes after the players announced it: no notice
// A join the players announced but had not handed over when they took this copy's starting
// checkpoint (RepeatHandOvers), with the game index its slot gets here (-1 until it enters).
struct Other {
  Join join;
  int32_t slot = -1;
};
Other g_other;
// Entries the relay named (NoteOwner) that are not the announced join's: each one's hand-over is
// made on its slot's first record, as the players' copies made it. With several joiners at one
// faceoff, a copy starting from its checkpoint has more than the one still to come that it names.
std::vector<Other> g_named;
std::mutex g_owner_mutex;
std::map<uint8_t, Join> g_owners;  // under it: by relay slot
uint32_t g_seen_type = 0;  // the last message type logged for the slot that is not live

uint32_t Qm(uint8_t* base) {
  const uint32_t facade = REX_LOAD_U32(kFacade);
  return facade ? REX_LOAD_U32(facade + 0x10) : 0;
}

PPCContext Frame(PPCContext& ctx, uint8_t* base, uint32_t size = 0x200) {
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - size) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  return c;
}

void AddSlot(PPCContext& ctx, uint8_t* base, uint32_t qm) {
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = qm;
  sub_8313AA50(c, base);
}

// The slot's human left: the drop handler (sub_831423E0) took its place in the merge away.
bool Closed(uint8_t* base, uint32_t qm, uint32_t index) {
  return index < REX_LOAD_U32(qm + kQmCount) && index < 12 && int32_t(REX_LOAD_U32(qm + kQmSlots + 4 * index)) == -1;
}

// A leaver's slot becomes the next player's: as the QueueManager's constructor and AddSlot leave a new
// one (sub_831438D0: its number, three flags, the state its inputs are decoded against, an empty queue).
// The game itself only ever adds slots, twelve in all, so without this a full lobby stayed one short.
void ReopenSlot(PPCContext& ctx, uint8_t* base, uint32_t qm, uint32_t index) {
  for (const uint32_t flags : {124u, 136u, 148u}) REX_STORE_U8(qm + flags + index, 0);
  std::memset(REX_RAW_ADDR(qm + 412 + kRecord * index), 0, kRecord);
  if (const uint32_t queue = REX_LOAD_U32(qm + kQmQueues + 4 * index)) {
    PPCContext c = Frame(ctx, base);
    c.r3.u64 = queue;
    sub_8360B290(c, base);
  }
  REX_STORE_U32(qm + kQmSlots + 4 * index, index);
  REXLOG_INFO("[midjoin] game index {} is open again: its player left", index);
}

// A slot queue's records waiting (a ring: +8 -> the read index, +0x18 the write index, +0x10 its size).
uint32_t Depth(uint8_t* base, uint32_t queue) {
  const uint32_t size = REX_LOAD_U32(queue + 0x10);
  const uint32_t read = REX_LOAD_U32(REX_LOAD_U32(queue + 8)), write = REX_LOAD_U32(queue + 0x18);
  return size ? (write + size - read) % size : 0;
}

// The skater bindings (run 45): a table of 0xA0-byte records at 0x83C86230, each a human's hold on
// a skater; sub_83521318 binds one (skater +0x22C = record +1). On the joiner's copy the joined
// skater went to record 0, on the players' to record 1. Logged with each record's team (+0), index
// (+1), +2, +3 and skater index in its team (+148, sub_8299F628: *(0x83C1D080 + 4 (team*20 + i))).
void SkaterWatch(uint8_t* base, const char* when) {
  std::string s;
  for (uint32_t k = 0; k < 12; ++k) {
    const uint32_t x = 0x83C86230 + 0xA0 * k;
    const int8_t team = int8_t(REX_LOAD_U8(x));
    const int32_t idx = int32_t(REX_LOAD_U32(x + 148));
    if (team < 0 && idx < 0) continue;
    int object = -1;
    if (team >= 0 && team < 2 && idx >= 0 && idx < 20) {
      const uint32_t p = REX_LOAD_U32(0x83C1D080 + 4 * (team * 20 + idx));
      for (int i = 0; i < 40 && p; ++i)
        if (REX_LOAD_U32(0x83C1D318 + 4 * i) == p) object = i;
    }
    s += fmt::format(" X{}:t{} i{} {} {} skater {} (o{})", k, team, int8_t(REX_LOAD_U8(x + 1)), int8_t(REX_LOAD_U8(x + 2)),
                     int8_t(REX_LOAD_U8(x + 3)), idx, object);
  }
  // The bind order (sub_83521220: the list at 0x83C85EE0 +2912 count, +2916 head, each node +8 ->
  // a record whose +1 is its index), each team's on-ice slots (team object +424 + 4 slot, the
  // skaters sub_83524C68 binds a record's +3 to) as object indices, and the home skaters' +556 owner.
  auto object_of = [&](uint32_t p) {
    for (int i = 0; i < 40 && p; ++i)
      if (REX_LOAD_U32(0x83C1D318 + 4 * i) == p) return i;
    return -1;
  };
  std::string order;
  if (const uint32_t n = REX_LOAD_U32(0x83C85EE0 + 2912); n && n <= 12)
    for (uint32_t node = REX_LOAD_U32(0x83C85EE0 + 2916), i = 0; node && i < 12; node = REX_LOAD_U32(node), ++i) {
      const uint32_t rec = REX_LOAD_U32(node + 8);
      order += fmt::format(" {}", rec ? int(int8_t(REX_LOAD_U8(rec + 1))) : -9);
    }
  std::string slots;
  for (uint32_t team = 0; team < 2; ++team) {
    const uint32_t t = REX_LOAD_U32(0x83C1D26C + 4 * team);
    slots += fmt::format(" t{}:", team);
    for (uint32_t k = 0; t && k < 7; ++k) slots += fmt::format(" {}", object_of(REX_LOAD_U32(t + 424 + 4 * k)));
  }
  std::string owners;
  for (uint32_t i = 0; i < 6; ++i)
    if (const uint32_t o = REX_LOAD_U32(0x83C1D318 + 4 * i))
      owners += fmt::format(" o{}:{}/{}", i, int8_t(REX_LOAD_U8(o + 556)), int32_t(REX_LOAD_U32(o + 144)));
  REXLOG_INFO("[midjoin] record {} bindings {}:{} | order{} | slots{} | owners{}", nhl::probe::StreamIndex(), when, s,
              order, slots, owners);
}

// The roster index of the skater a joiner at `entry` controls if he comes in now.
uint32_t SkaterNow(uint8_t* base, uint32_t team, uint32_t entry) {
  static constexpr uint32_t kEntryRoster[6] = {1, 2, 0, 13, 12, 18};
  uint32_t roster = entry < 6 ? kEntryRoster[entry] : 1;
  // The goalie who started, also while he is pulled: a team starts either of its two (+38086, lobby_positions.cpp).
  if (const uint32_t teams = REX_LOAD_U32(0x83C1D610); entry == 5 && teams)
    if (const uint32_t g = REX_LOAD_U8(teams + 38520 * team + 38086); g == 18 || g == 19) roster = g;
  // A human holds its position's on-ice slot, and line changes put the roster's players through
  // it. With another unit on the ice (a power play, the second line) the first-line player sits
  // on the bench: the joiner's record then got no slot and the joiner watched from the bench
  // (run 86: LD given skater 12 while 15 played LD). So the skater in the position's slot now
  // (team object +424 + 4 slot: G, LD, RD, LW, C, RW; the same on every copy at this record),
  // unless a human's record holds it (+2, SkaterWatch) or it is not this team's. A team killing a
  // penalty may have a human there or nobody (no RW slot): then, when the first-line player is off the
  // ice, a CPU at the joiner's end of the rink, else any on the ice (run x1: a LW sat until the next
  // whistle behind two CPU defenders). HoldFirstLine (team_play_lines.cpp) gives him back his own
  // position's player at the next whistle.
  {
    static constexpr uint32_t kEntrySlot[6] = {4, 5, 3, 2, 1, 0};
    const uint32_t team_object = team < 2 ? REX_LOAD_U32(0x83C1D26C + 4 * team) : 0;
    auto in_slot = [&](uint32_t slot) {
      const uint32_t skater = team_object ? REX_LOAD_U32(team_object + 424 + 4 * slot) : 0;
      int object = -1;
      for (int i = 0; i < 40 && skater; ++i)
        if (REX_LOAD_U32(0x83C1D318 + 4 * i) == skater) object = i;
      return object >= 0 && uint32_t(object / 20) == team ? object : -1;
    };
    auto is_held = [&](int object) {
      for (uint32_t k = 0; k < 12; ++k) {
        const uint32_t x = 0x83C86230 + 0xA0 * k;
        if (int8_t(REX_LOAD_U8(x)) == int8_t(team) && int8_t(REX_LOAD_U8(x + 2)) == object) return true;  // +2: its skater object
      }
      return false;
    };
    int object = entry < 6 ? in_slot(kEntrySlot[entry]) : -1;
    bool held = object >= 0 && is_held(object);
    if (entry < 5 && (object < 0 || held)) {
      bool on = false;
      for (uint32_t s = 1; s <= 5; ++s) on |= in_slot(s) == int(team * 20 + roster);
      static constexpr uint32_t kForward[5] = {3, 5, 4, 1, 2}, kDefence[5] = {1, 2, 3, 5, 4};
      for (const uint32_t s : entry <= 2 ? kForward : kDefence) {
        if (on) break;
        const int other = in_slot(s);
        if (other < 0 || is_held(other) || REX_LOAD_U8(nhl::skaters::Penalty(int(team), other % 20) + 2)) continue;
        object = other, held = false, on = true;
      }
    }
    if (object >= 0 && !held) {
      roster = uint32_t(object % 20);
    }
  }
  return roster;
}

// The roster place his own player goes into. A skater's in 5 on 5 is his position's first-line player, whom he gets
// back at the next whistle at the latest (HoldFirstLine). Nobody moves a goalie or a 3 on 3 joiner to another
// player: theirs is the one they control, `now`. A goalie whose team had started its second one played the
// match as that one, his own build on the bench (a player's report, 2026-12-26).
uint32_t ProPlace(uint32_t entry, uint32_t now) {
  static constexpr uint32_t kFirstLine[5] = {1, 2, 0, 13, 12};
  return entry < 5 && !nhl::online::ThreeOnThree() ? kFirstLine[entry] : now;
}

// The position's lineup entry becomes the slot's, on the record every copy does it on.
void Give(PPCContext& ctx, uint8_t* base) {
  SkaterWatch(base, "before the hand-over");
  g_given = true;
  g_any_joined = true;
  g_given_ms = NowMs();
  g_after_give = 0;
  if (g_join.self && g_playing) g_own_after = 0;
  const uint32_t gd = REX_LOAD_U32(kGameData);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * g_join.team) : 0;
  if (!lineup) return;
  // NHL_TEST_JOIN_REMOTE=1 (rig bisect): the joiner's copy holds its own entry in the remote form.
  static const bool remote_form = [] {
    const char* v = std::getenv("NHL_TEST_JOIN_REMOTE");
    return v && *v == '1';
  }();
  // Never while it only watches: a full lobby's thirteenth holds index 11 as an alias, and took the twelfth
  // player's hand-over for its own. Its inputs then went out on their position, and the merge, which takes
  // no two inputs for one position, stopped on every copy (run ch3 2026-12-21).
  const bool own = g_playing && uint32_t(g_slot) == REX_LOAD_U8(kLocalSlot) && !remote_form;
  // Another human's entry as this copy holds one (its settings and the bytes a copy keeps for
  // an entry that is not its own); an own entry for the joiner.
  uint32_t model = 0;
  for (uint32_t team = 0; team < 2 && !model; ++team) {
    const uint32_t l = REX_LOAD_U32(gd + 0x68 + 4 * team);
    for (uint32_t e = 0; l && e < 6; ++e) {
      const uint32_t code = REX_LOAD_U32(l + kEntry * e);
      if (code != 0xFFFFFFFF && (own || code != 0)) {
        model = l + kEntry * e;
        break;
      }
    }
  }
  PPCContext c = Frame(ctx, base, 0x400);
  const uint32_t buf = c.r1.u32 + 0x80, at = buf + kEntry * g_join.entry;
  std::memcpy(REX_RAW_ADDR(buf), REX_RAW_ADDR(lineup), kLineup);
  if (REX_LOAD_U32(at) != 0xFFFFFFFF)
    REXLOG_WARN("[midjoin] team {} entry {} had owner {:08X}", g_join.team, g_join.entry, REX_LOAD_U32(at));
  if (model) std::memcpy(REX_RAW_ADDR(at), REX_RAW_ADDR(model), kEntry);
  REX_STORE_U32(at, own ? 0 : uint32_t(g_slot + 1) << 8);
  std::memset(REX_RAW_ADDR(at + 4), 0, 17);
  std::memcpy(REX_RAW_ADDR(at + 4), g_join.name.data(), g_join.name.size());
  REX_STORE_U8(at + 0x1C, 1);
  // Their own control settings, not the model's.
  const std::string join_text = fmt::format("{}:{}:{}", g_join.team, g_join.entry, g_join.name);
  const nhl::midjoin::Controls controls = nhl::midjoin::ControlsOf(join_text);
  nhl::midjoin::SetEntryControls(base, at, controls);
  REXLOG_INFO("[controls] {} plays with {}{}{}{}{}{}", g_join.name, controls[0], controls[1], controls[2], controls[3], controls[4],
              controls[5]);
  // The position they come with (0 G), else -1: as a match's start leaves it, not the model's.
  REX_STORE_U32(at + 0x18, g_join.entry == 5 ? 0u : 0xFFFFFFFFu);
  // The ids as this copy's player sees them: the joiner's own copy sets everyone's (a spectator
  // has none), any other copy the joiner's.
  int own_team = own ? int(g_join.team) : -1;
  for (uint32_t team = 0; team < 2 && own_team < 0; ++team)
    for (uint32_t e = 0, l = REX_LOAD_U32(gd + 0x68 + 4 * team); l && e < 6; ++e)
      if (REX_LOAD_U32(l + kEntry * e) == 0) own_team = int(team);
  auto id = [&](uint32_t team, uint32_t e) { return uint8_t(int(team) == own_team ? e : 6 + e); };
  if (own_team >= 0) REX_STORE_U8(at + kEntryId, id(g_join.team, g_join.entry));
  if (own)
    for (uint32_t team = 0; team < 2; ++team)
      for (uint32_t e = 0, l = REX_LOAD_U32(gd + 0x68 + 4 * team); l && e < 6; ++e) {
        if (REX_LOAD_U32(l + kEntry * e) == 0xFFFFFFFF) continue;
        REX_STORE_U8(l + kEntry * e + kEntryId, id(team, e));
        if (team == g_join.team && e != g_join.entry) REX_STORE_U8(buf + kEntry * e + kEntryId, id(team, e));
      }
  // +0x28: the roster index (in its team) of the skater the human controls; its skater record's
  // +148 comes from it (run 49). Copied from the model entry it was Player2's, so the joiner's record
  // asked for Player2's skater, and each copy settled the two records in its own bind order (runs
  // 46-48: a split). The position's first-line player instead: the roster holds the forward lines as
  // LW, C, RW triples from 0, the defence pairs LD, RD from 12 and the goalies from 18 (the on-ice
  // slots at a faceoff, run 48); the lineup entries are C, RW, LW, RD, LD, G.
  // NHL_JOIN_SKATER=<n> (rig test) overrides it.
  uint32_t roster = SkaterNow(base, g_join.team, g_join.entry);
  {
    if (const char* v = std::getenv("NHL_JOIN_SKATER")) roster = uint32_t(std::atoi(v));
    if (g_repeat_roster >= 0) roster = uint32_t(g_repeat_roster);
    REX_STORE_U32(at + 0x28, roster);
    REXLOG_INFO("[midjoin] the joiner's entry controls roster skater {}", roster);
  }
  // +288: the team's entries with an owner (sub_82C362D8 keeps it).
  uint32_t owned = 0;
  for (uint32_t e = 0; e < 6; ++e) owned += REX_LOAD_U32(buf + kEntry * e) != 0xFFFFFFFF;
  REX_STORE_U8(buf + 288, uint8_t(owned));
  c.r3.u64 = gd;
  c.r4.u64 = g_join.team;
  c.r5.u64 = 5;
  c.r6.u64 = buf;
  c.r7.u64 = kLineup;
  sub_82C37508(c, base);
  SkaterWatch(base, "after the lineup change");
  // The joiner's pad input (NhlLocal + 432): a spectator's copy turns it off (sub_8314DAE0), and
  // with it off each frame's local pad read (sub_8360F950) gives a local controller a blank pad,
  // so the joiner's input carried no stick (runs 22-29). A player's copy has it on.
  if (own) {
    if (const uint32_t local = REX_LOAD_U32(kNhlLocal)) {
      REXLOG_INFO("[midjoin] own pad input was {}: on", REX_LOAD_U8(local + 432));
      REX_STORE_U8(local + 432, 1);
    }
    // The side this copy's player is on: the setup pins a spectator's to 0 (observer.cpp), and the grades on the screen
    // look for him in that side's lineup only. An away joiner was not found: his position score stayed at F.
    if (const uint32_t session = REX_LOAD_U32(kSession)) {
      REXLOG_INFO("[midjoin] own side was {}: {}", int32_t(REX_LOAD_U32(session + kLocalSide)), g_join.team);
      REX_STORE_U32(session + kLocalSide, g_join.team);
    }
  }
  c = Frame(ctx, base, 0x400);
  sub_8313D6F0(c, base);
  SkaterWatch(base, "after sub_8313D6F0");
  nhl::midjoin::SeatPro(ctx, base, join_text, g_join.team, ProPlace(g_join.entry, roster));
  // A team killing a penalty: its lines take the new human in now (a repeat's come with the restore).
  if (!g_repeat_quiet && g_repeat_roster < 0) {
    c = Frame(ctx, base, 0x400);
    LinesForNewHuman(c, base, int(g_join.team));
  }
  // The joiner's own controller is the one its copy has had since its spectator setup: it holds
  // that time's pads, heading (+0x58) and +0x61, where the other copies make a fresh one for the
  // position (run 18: those fields differed, and the copies drifted 160 records later). Start it
  // as a fresh controller.
  if (own) {
    const uint32_t input = REX_LOAD_U32(kInputSystem);
    for (uint32_t k = input ? REX_LOAD_U32(input) : 0, n = 0; k && n < 16; k = REX_LOAD_U32(k + 4), ++n) {
      if (REX_LOAD_U32(k + 0x54) != 0) continue;
      std::memset(REX_RAW_ADDR(k + 0x14), 0, 0x40);  // current and previous pads
      REX_STORE_U32(k + 0x58, 0);                     // heading
      REX_STORE_U8(k + 0x61, 0);  // 1 (as on a player's own controller) drifted, run 27
      // The pad it reads (+0x10): a spectator's local controller keeps the constructor's 1, which no
      // user plays on; a player's reads the signed-in user's pad, 0 (run 22: the joiner's stick never
      // reached its sent input).
      REX_STORE_U32(k + 0x10, 0);
      REXLOG_INFO("[midjoin] own controller {:08X} reset as a fresh one", k);
    }
  }
  REXLOG_INFO("[midjoin] record {}: team {} entry {} is {}'s (slot {}{})", nhl::probe::StreamIndex(), g_join.team, g_join.entry, g_join.name, g_slot,
              own ? ", this copy" : g_repeat_roster >= 0 ? ", repeated from the checkpoint" : "");
  if (g_repeat_roster >= 0 || g_repeat_quiet) return;  // an old hand-over: no notice, and the players sent its lineup
  // Everyone's top-right corner (renderer/core/nhl_chat_overlay.cpp): who came in, and where.
  {
    static constexpr const char* kEntryNames[6] = {"Center", "Right Wing", "Left Wing", "Right Defense",
                                                   "Left Defense", "Goalie"};
    const char* where = g_join.entry < 6 ? kEntryNames[g_join.entry] : "a position";
    nhl::chat::PostMatchNotice(own ? "You joined the match" : g_join.name + " joined the match",
                               fmt::format("{}, {} team", where, g_join.team == 0 ? "home" : "away"));
  }
  nhl::midjoin::Dump(base, "given");
  SkaterWatch(base, "at the end of the hand-over");
  // Blaze sends the next waiting join only once a lineup shows this one seated (midmatch_flow.rs
  // lineup): without this it came at the next faceoff, and a second joiner waited for the one
  // after (run r07 2026-12-20: Player3 waited the rest of the match behind Player4).
  nhl::c1::SendLineup(base, "after the hand-over");
}

// The joined position's controller, whole, every 30 stagings after the hand-over (rig diagnosis).
void ControllerDump(uint8_t* base) {
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  const uint32_t gd = REX_LOAD_U32(kGameData);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * g_join.team) : 0;
  if (!input || !lineup) return;
  const uint32_t code = REX_LOAD_U32(lineup + kEntry * g_join.entry);
  for (uint32_t c = REX_LOAD_U32(input), n = 0; c && n < 16; c = REX_LOAD_U32(c + 4), ++n) {
    if (REX_LOAD_U32(c + 0x54) != code && REX_LOAD_U32(c + 0x54) != 0) continue;  // and the local one
    std::string s;
    for (uint32_t at = 0; at < 0x100; ++at) s += fmt::format("{:02x}", REX_LOAD_U8(c + at));
    REXLOG_INFO("[midjoin] record {}: controller {:08X} for {:08X}: {}", nhl::probe::StreamIndex(), c, code, s);
  }
  // The local pad path (rig diagnosis): NhlLocal's pad readers (+752, 8 x {+16 device, +20 code}),
  // the codes in use (+788), input on (+432), and the sampler's buffer for code 0 (+800: +8 count,
  // +12 the buffers, 124 bytes per code, +120 queued pads), which sub_8360F950 pops into a local
  // controller each frame.
  if (const uint32_t local = REX_LOAD_U32(kNhlLocal)) {
    std::string s = fmt::format("on {} +804 {} codes", REX_LOAD_U8(local + 432), REX_LOAD_U8(local + 804));
    for (uint32_t i = 0; i < 8; ++i) s += fmt::format(" {}", REX_LOAD_U8(local + 788 + i));
    s += " readers";
    for (uint32_t i = 0; i < 8; ++i)
      if (const uint32_t r = REX_LOAD_U32(local + 752 + 4 * i))
        s += fmt::format(" [{} {:08X} dev {} code {}]", i, REX_LOAD_U32(r), REX_LOAD_U32(r + 16), REX_LOAD_U32(r + 20));
    const uint32_t sampler = local + 800, buffers = REX_LOAD_U32(sampler + 8);
    s += fmt::format(" sampler started {} buffers {}", REX_LOAD_U8(sampler + 4), buffers);
    for (uint32_t b = 0; b < buffers && b < 4; ++b) {
      const uint32_t at = REX_LOAD_U32(sampler + 12 + 4 * b);
      if (!at) continue;
      s += fmt::format(" [{} queued {} pad ", b, REX_LOAD_U32(at + 120));
      for (uint32_t k = 0; k < 12; ++k) s += fmt::format("{:02x}", REX_LOAD_U8(at + k));
      s += "]";
    }
    REXLOG_INFO("[midjoin] record {}: local pads: {}", nhl::probe::StreamIndex(), s);
  }
}

// In SYNCHING (rig diagnosis): what the frame-skip check sub_828A0360 tests, each staging. Its
// counter counts frames when the current game (*0x83BFE998) and *0x83B6DCFC are set, the object at
// *0x83B6DD60 answers its vfn 0x40 true, and every valid staged entry shows 0x200.
void SkipGateLog(PPCContext& ctx, uint8_t* base) {
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  const uint32_t game = REX_LOAD_U32(0x83BFE998), dcfc = REX_LOAD_U32(0x83B6DCFC), obj = REX_LOAD_U32(0x83B6DD60);
  uint32_t answer = 0xFF;
  if (obj) {
    PPCContext c = Frame(ctx, base);
    c.r3.u64 = obj;
    const uint32_t fn = REX_LOAD_U32(REX_LOAD_U32(obj) + 0x40);
    {
      PPCContext& ctx = c;
      REX_CALL_INDIRECT_FUNC(fn);
    }
    answer = c.r3.u32 & 0xFF;
  }
  std::string flags;
  for (uint32_t i = 0; input && i < 4; ++i)
    flags += fmt::format(" {}:{:08X}/{}", i, REX_LOAD_U32(input + 0x14 + 8 * i), REX_LOAD_U8(input + 0x14 + 8 * i + 4));
  const uint32_t local = REX_LOAD_U32(kNhlLocal), own = REX_LOAD_U8(kLocalSlot);
  REXLOG_INFO("[midjoin] skip gate: game {:08X} dcfc {:08X} vfn40 {} staged{} own {} local {:08X}/{}", game, dcfc, answer,
              flags, own, local ? REX_LOAD_U32(local + 0x1C0 + 8 * own) : 0, local ? REX_LOAD_U8(local + 0x1C4 + 8 * own) : 0);
}

// Takes up the latest RSJOIN (game thread). A join whose slot is live here finishes first (its
// hand-over comes with the records); one that was only announced is dropped, and on a player's
// copy the comm row it had taken for the relay slot is let go.
void Adopt(uint8_t* base) {
  if (g_env_join) return;
  std::string announced;
  {
    std::lock_guard lock(g_announced_mutex);
    announced = g_announced;
  }
  if (announced == g_join.text) return;
  if (g_slot >= 0 && !g_given) return;
  // Still replaying towards live: the records ahead may hold this join's hand-over (Blaze moves
  // RSJOIN on once the players made it), so it is kept until this copy is live. A join that was
  // called off instead is dropped then.
  if (g_join.set && !g_given && nhl::observer::CatchingUp()) return;
  if (g_row_set && g_slot < 0 && g_comm && g_row < 12) {
    REX_STORE_U8(g_comm + kCommRows + 8 * g_row + 4, 0);
    REXLOG_INFO("[midjoin] {}'s join was called off: relay slot {} has no row again", g_join.name, g_row);
  }
  g_join = Parse(announced);
  g_row_set = g_given = g_ready_sent = false;
  g_slot = g_after_give = -1;
  g_seen_type = 0;
  if (g_join.set && nhl::observer::On() && g_playing) nhl::c1::SendJoinKnown(g_join.text);
  if (g_join.set)
    REXLOG_INFO("[midjoin] next join: team {} entry {} for {}{}", g_join.team, g_join.entry, g_join.name,
                g_join.self ? " (this copy)" : "");
}

}  // namespace

namespace nhl::midjoin {

void Announce(const std::string& rsjoin) {
  if (g_env_join) return;
  std::lock_guard lock(g_announced_mutex);
  if (g_announced != rsjoin) REXLOG_INFO("[midjoin] RSJOIN '{}'", rsjoin);
  g_announced = rsjoin;
}

bool Announced(const std::string& join) {
  std::lock_guard lock(g_announced_mutex);
  return g_env_join ? join == g_env_join : join == g_announced;
}

void SeatAsked() { g_seat_asked = true; }

std::vector<nhl::c1::HumanEntry> HumanEntries(uint8_t* base);

void OnFeed(PPCContext& ctx, uint8_t* base, bool live) {
  Adopt(base);
  if (g_seat_asked.exchange(false)) g_ready_sent = false;
  // The humans each team has now, for the chooser (TeamHumans).
  if (const uint32_t gd = REX_LOAD_U32(kGameData))
    for (uint32_t team = 0; team < 2; ++team) {
      const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team);
      int n = 0;
      for (uint32_t e = 0; lineup && e < 6; ++e) n += REX_LOAD_U32(lineup + kEntry * e) != 0xFFFFFFFF;
      g_team_humans[team] = n;
    }
  if (Seats().pick >= 0) {  // for the chooser on screen
    constexpr uint8_t kSeat[6] = {4, 5, 3, 2, 1, 0};  // by lineup entry (C, RW, LW, RD, LD, G)
    std::array<std::string, 12> names;
    for (const auto& h : HumanEntries(base)) names[h.team * 6 + kSeat[h.entry]] = h.name;
    std::lock_guard lock(g_names_mutex);
    g_seat_names = std::move(names);
  }
  // NHL_TEST_SEAT_ASK=<position> (rigs): the spectator asks for it as the pause menu's Join Match
  // does, once it plays live and Blaze lists the position open.
  static const char* const ask = std::getenv("NHL_TEST_SEAT_ASK");
  static bool asked = false;
  if (ask && !asked && live && !g_playing) {
    for (int i = 0; i < 12; ++i)
      if (SeatText(i) == ask && Seats().open[i]) asked = AskSeat(i);
  }
  // NHL_SPECTATOR_PAD=1 (test): the spectator's local pad on (NhlLocal + 432, which its setup turns
  // off with sub_8314DAE0), so START reaches the game and opens the spectator pause menu (Join
  // Match). Its input records never leave this copy (the input driver is the feeder's).
  static const bool spectator_pad = [] {
    const char* v = std::getenv("NHL_SPECTATOR_PAD");
    return v && *v == '1';
  }();
  if (spectator_pad && !g_playing)
    if (const uint32_t local = REX_LOAD_U32(kNhlLocal); local && !REX_LOAD_U8(local + 432)) {
      REX_STORE_U8(local + 432, 1);
      REXLOG_INFO("[midjoin] spectator pad input on");
    }
  if (!g_join.self || g_playing || g_ready_sent || !live) return;
  // Not while its intermission screens are still being tapped through (observer AutoConfirm):
  // the relay hands the position over at the next faceoff, and a copy that takes it with the
  // EASHL intermission screen up keeps that screen over half of its view (runs 63-66).
  if (nhl::observer::AutoConfirm()) return;
  // His player first: every copy must hold it before the relay lets him in.
  g_ready_sent = nhl::observer::SendOwnPro(OwnPro(ctx, base, g_join.entry), OwnControls(base)) && nhl::observer::SendJoinReady();
  if (g_ready_sent) REXLOG_INFO("[midjoin] live: told the relay this copy may take its position");
}

std::string LineupText(uint8_t* base) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  std::string out;
  for (uint32_t team = 0; gd && team < 2; ++team) {
    const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team);
    for (uint32_t e = 0; lineup && e < 6; ++e) {
      const uint32_t at = lineup + kEntry * e;
      if (REX_LOAD_U32(at) == 0xFFFFFFFF) continue;  // the CPU's
      std::string name;
      for (uint32_t i = 0; i < 16; ++i) {
        const char c = char(REX_LOAD_U8(at + 4 + i));
        if (!c) break;
        if (c == ',' || c == ':' || uint8_t(c) < 0x20) { name.clear(); break; }
        name += c;
      }
      if (name.empty()) continue;
      out += fmt::format("{}{}:{}:{}", out.empty() ? "" : ",", team, e, name);
    }
  }
  return out;
}

std::vector<nhl::c1::HumanEntry> HumanEntries(uint8_t* base) {
  std::vector<nhl::c1::HumanEntry> out;
  const uint32_t gd = REX_LOAD_U32(kGameData);
  for (uint32_t team = 0; gd && team < 2; ++team) {
    const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * team);
    for (uint32_t e = 0; lineup && e < 6; ++e) {
      const uint32_t at = lineup + kEntry * e;
      const uint32_t code = REX_LOAD_U32(at);
      if (code == 0xFFFFFFFF) continue;  // the CPU's
      // 0: this copy's own entry; else (game index + 1) << 8, as Give writes it.
      const uint32_t slot = code == 0 ? REX_LOAD_U8(kLocalSlot) : (code >> 8) - 1;
      std::string name;
      for (uint32_t i = 0; i < 16; ++i) {
        const char c = char(REX_LOAD_U8(at + 4 + i));
        if (!c) break;
        name += c;
      }
      if (name.empty() || slot >= 12) continue;
      out.push_back({uint8_t(team), uint8_t(e), uint8_t(slot), uint8_t(REX_LOAD_U32(at + 0x28)), name, EntryControls(base, at)});
    }
  }
  // The join announced and not yet handed over: a copy starting here makes its hand-over when
  // the players do (slot 0xFF; run r47: the players took the checkpoint 2 s before the hand-over).
  if (g_join.set && !g_given && std::none_of(out.begin(), out.end(), [](const auto& h) { return h.name == g_join.name; }))
    out.push_back({uint8_t(g_join.team), uint8_t(g_join.entry), 0xFF, 0, g_join.name});
  return out;
}

void NoteOther(uint32_t index);

// Settings changed in the pause menu since the match began, for a copy that did not get the message. A copy that
// plays gets it, and one's own change must not go back to an older checkpoint's.
void AgreeControls(PPCContext& ctx, uint8_t* base, const std::vector<nhl::c1::HumanEntry>& humans) {
  const uint32_t gd = REX_LOAD_U32(kGameData);
  std::string changed;
  for (const auto& h : humans) {
    if (h.team > 1 || h.entry > 5 || h.slot == 0xFF || !h.controls) continue;
    const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * h.team), at = lineup + kEntry * h.entry;
    if (!lineup || REX_LOAD_U32(at) == 0xFFFFFFFF || EntryControls(base, at) == *h.controls) continue;
    SetEntryControls(base, at, *h.controls);
    changed += " " + h.name;
  }
  if (changed.empty()) return;
  PPCContext c = Frame(ctx, base, 0x400);
  sub_8313D6F0(c, base);
  REXLOG_INFO("[controls] as the checkpoint has them now:{}", changed);
}

std::vector<uint8_t> RepeatHandOvers(PPCContext& ctx, uint8_t* base, const std::vector<nhl::c1::HumanEntry>& humans) {
  std::vector<uint8_t> done;
  const uint32_t gd = REX_LOAD_U32(kGameData);
  if (!gd) return done;
  // A pending hand-over this checkpoint no longer has was called off before its slot entered.
  if (g_other.join.set && g_other.slot < 0 &&
      std::none_of(humans.begin(), humans.end(), [](const auto& h) { return h.slot == 0xFF && h.name == g_other.join.name; }))
    g_other = Other{};
  for (const auto& h : humans)
    if (h.controls && h.slot != 0xFF) KeepControls(fmt::format("{}:{}:{}", h.team, h.entry, h.name), *h.controls);
  for (const auto& h : humans) {
    if (h.team > 1 || h.entry > 5) continue;
    if (h.slot == 0xFF) {
      if (std::any_of(g_named.begin(), g_named.end(), [&](const Other& o) { return o.join.name == h.name; })) continue;
      // Still to be handed over: by this copy too, when its slot enters (NoteOther), unless it is
      // this copy's announced join already.
      if ((!g_join.set || h.name != g_join.name) && !g_other.join.set) {
        g_other = Other{Join{true, false, h.team, h.entry, h.name, ""}, -1};
        REXLOG_INFO("[midjoin] the checkpoint has {}'s hand-over still to come (team {} entry {})", h.name, h.team, h.entry);
        const bool held = std::any_of(humans.begin(), humans.end(), [](const auto& o) { return o.slot == g_unowned; });
        if (g_unowned >= 0 && !held) NoteOther(uint32_t(std::exchange(g_unowned, -1)));
      }
      continue;
    }
    // The announced join (this copy's own, or one whose hand-over this copy is about to make)
    // comes by its own hand-over: twice would change the lineup twice. Unless the players made it
    // before this copy's start: that one is this checkpoint's.
    std::erase_if(g_named, [&](const Other& o) { return o.slot == h.slot; });
    const bool announced = g_join.set && !g_join.self && !g_given && g_slot == h.slot && h.name == g_join.name;
    // By slot, not by name: one who left and asked again is here with the place they had before.
    if (g_join.set && h.slot == g_slot && !announced) continue;
    const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * h.team);
    if (!lineup) continue;
    const uint32_t at = lineup + kEntry * h.entry;
    std::string have;
    for (uint32_t i = 0; i < 16 && REX_LOAD_U8(at + 4 + i); ++i) have += char(REX_LOAD_U8(at + 4 + i));
    if (REX_LOAD_U32(at) != 0xFFFFFFFF && have == h.name) continue;
    // Give works on the announced join; it is put back after.
    const Join join = g_join;
    const int32_t slot = g_slot, after = g_after_give;
    const bool given = g_given;
    const int64_t given_ms = g_given_ms;
    g_join = Join{true, false, h.team, h.entry, h.name, ""};
    g_slot = h.slot;
    g_repeat_roster = h.roster;
    REXLOG_INFO("[midjoin] the checkpoint has {} at team {} entry {} (slot {}, skater {}): repeating the hand-over",
                h.name, h.team, h.entry, h.slot, h.roster);
    Give(ctx, base);
    done.push_back(h.slot);
    g_repeat_roster = -1;
    g_join = join;
    g_slot = slot;
    g_after_give = after;
    g_given = given || announced;
    g_given_ms = given_ms;
  }
  if (!g_playing) AgreeControls(ctx, base, humans);
  return done;
}

bool Playing() { return g_playing; }

int OwnTeam() { return g_playing ? g_own_team.load() : -1; }

std::array<std::string, 12> SeatNames() {
  std::lock_guard lock(g_names_mutex);
  return g_seat_names;
}

std::array<int, 2> TeamHumans() { return {g_team_humans[0].load(), g_team_humans[1].load()}; }
bool AnyJoined() { return g_any_joined; }

void ForgetHumans() {
  g_team_humans[0] = g_team_humans[1] = 0;
  std::lock_guard lock(g_names_mutex);
  g_seat_names = {};
}
bool ScreenUp() { return g_screen_up.load(std::memory_order_relaxed); }
bool CloseLeftoverScreen() {
  // A on its Coach Feedback page opens the menu, A on Resume Game closes it (run 66, by hand); the
  // screen takes a moment to come up and ignores presses meanwhile (run 70: two presses at 0.3 and
  // 1.1 s left it open). So a tap every 0.4 s until the game's screen stack is empty: with a fixed
  // 3.6 s window, a joiner who came in during an intermission played a period behind it (run s12).
  const int64_t at = g_leftover_ms.load();
  // Every opponent left within these 15 s: the pause menu's screen is up under the box with the XP, not his leftover.
  if (!at || !g_playing.load(std::memory_order_relaxed) || OpponentsLeft()) return false;
  const int64_t t = NowMs() - at;
  return g_screen_up.load(std::memory_order_relaxed) && t >= 400 && t < 15000 && t % 400 < 120;
}
void OnAptTrace(std::string_view text) {
  if (text.find("[ion.state.MenuState] ::Activate") != std::string_view::npos) {
    g_menus_up = true;
    ++g_menus_shown;
  }
  if (g_menus_up.load(std::memory_order_relaxed)) nhl::midjoin::TestControls(REX_KERNEL_MEMORY()->virtual_membase());
  if (text.find("[ion.manager.StateManager]") != std::string_view::npos) {
    if (text.find("Adding state to queue") != std::string_view::npos) g_menu_change_ms = -1;
    else if (text.find("OnStateTransitionCompleted") != std::string_view::npos) g_menu_change_ms = NowMs();
  }
  // "InviteModule::onEvent(EVENT_INVITE_GAME_JOIN_FAILED,This game session is no longer available.)"
  if (text.find("InviteModule::onEvent(EVENT_INVITE_GAME_JOIN_FAILED") != std::string_view::npos) nhl::observer::RemoteSpectateRefused();
  if (text.find("gamesetup.Session::_HandleRosterCheck") != std::string_view::npos) g_checks_ms = -1;
  else if (g_checks_ms == -1 && text.find("eventId: EVENT_TUNER_CHECK_") != std::string_view::npos) g_checks_ms = NowMs();
  constexpr std::string_view kStack = "changeMainScreen() Screen Stack = ";
  if (const size_t at = text.find(kStack); at != std::string_view::npos) {
    const std::string_view stack = text.substr(at + kStack.size());
    g_screen_up = stack.find("coachFeedback") != std::string_view::npos || stack.find("PauseMenuScreen") != std::string_view::npos ||
                  stack.find("GameScoutingReportScreen") != std::string_view::npos;
  }
}
void GoComes() {
  g_checks_ms = 0;
  g_go_ms = NowMs();
}
bool SetupChecked() {
  const int64_t now = NowMs(), checked = g_checks_ms;
  return (checked > 0 && now - checked >= 200) || now - g_go_ms > 8000;
}
bool MenusReady() {
  const int64_t at = g_menu_change_ms.load();
  return at >= 0 && NowMs() - at > 2000;
}
bool MenusUp() { return g_menus_up.load(std::memory_order_relaxed); }
uint32_t MenusShown() { return g_menus_shown.load(std::memory_order_relaxed); }
uint32_t Comm() { return g_comm; }

void BeforeReceive(uint8_t* base, uint32_t comm) {
  g_comm = comm;
  Adopt(base);
  if (nhl::observer::On() || !REX_LOAD_U8(comm + kCommStarted)) return;
  // DirtySDK's input queue (comm+12) reads a round's entries for the indices below its player
  // count (+1500) only, and gives kind 5 for one the round's roster does not name (+6799: it goes
  // by roster versions). A joiner's index is past the count the match began with. Kept for the
  // whole match, not only while its join is the announced one (RSJOIN moves on once the copies
  // made the hand-over).
  if (g_row_set && g_row < 12) g_count_floor = std::max(g_count_floor, g_row + 1);
  if (g_count_floor) {
    const uint32_t dist = REX_LOAD_U32(comm + 12);
    if (dist && REX_LOAD_U8(dist + 6799) && REX_LOAD_U32(dist + 1500) < g_count_floor) {
      REXLOG_INFO("[midjoin] input queue: {} players, was {}", g_count_floor, REX_LOAD_U32(dist + 1500));
      REX_STORE_U32(dist + 1500, g_count_floor);
    }
  }
  const uint32_t qm = Qm(base);
  if (!qm) return;
  // A leaver's last input is not the next player's: until theirs comes the comm would repeat it.
  for (uint32_t i = 0; i < 12; ++i)
    if (REX_LOAD_U8(comm + kCommRows + 8 * i + 4) && Closed(base, qm, REX_LOAD_U32(comm + kCommRows + 8 * i)))
      REX_STORE_U32(comm + kCommSaved + kCommSavedSize * i, 0);
  if (!g_join.set || g_row_set) return;
  // The relay gives the joiner its lowest slot nobody had, which is the comm's lowest unused row.
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (REX_LOAD_U8(comm + kCommRows + 8 * i + 4)) continue;
    const uint32_t index = REX_LOAD_U32(qm + kQmCount);
    REX_STORE_U32(comm + kCommRows + 8 * i, index);
    REX_STORE_U8(comm + kCommRows + 8 * i + 4, 1);
    g_row_set = true;
    g_row = i;
    REXLOG_INFO("[midjoin] relay slot {} will be game index {}", i, index);
    nhl::c1::SendJoinKnown(g_join.text);
    return;
  }
  // None: the relay gives a leaver's (QmInput takes whichever the first input comes from).
  g_row_set = true;
  g_row = 12;
  REXLOG_INFO("[midjoin] every relay slot was used: {} gets a leaver's", g_join.name);
  nhl::c1::SendJoinKnown(g_join.text);
}

// A spectator's own game index (the local slot byte) is the player count when it began to
// watch: with two players, every waiting joiner's copy is index 2. Once another joiner takes that
// index, or this joiner's own turn comes at a later one, it moves (its NhlLocal per-slot entry,
// +0x1C0, with it; a spectator's +0x1C4 flag is already 0). Run r08 2026-12-20: Player3 kept 2
// after Player4 entered as 2, refused its own hand-over at 3 and dropped out.
//
// Past the twelfth there is no free one: index 12 aliases player 12's (observer_alias.cpp), whose own
// entry stays as it is, until this copy's turn comes with a leaver's index.
// gd's local index (1-based) goes with it: the drop handler reads this copy's own entry by it, and one
// left at the old index took another player's leaving there for this copy's own.
void MoveOwnIndex(uint8_t* base, uint32_t to, const char* why) {
  const uint32_t from = REX_LOAD_U8(kLocalSlot), local = REX_LOAD_U32(kNhlLocal), gd = REX_LOAD_U32(kGameData);
  const bool aliased = nhl::observer::IsAliased(), alias = to >= kSlots;
  if (aliased ? alias : from == to) return;
  if (local) {
    if (!alias && !aliased)
      std::memcpy(REX_RAW_ADDR(local + 0x1C0 + 8 * to), REX_RAW_ADDR(local + 0x1C0 + 8 * from), 8);
    if (!alias && aliased) std::memset(REX_RAW_ADDR(local + 0x1C0 + 8 * to), 0, 8);
    if (!aliased) std::memset(REX_RAW_ADDR(local + 0x1C0 + 8 * from), 0, 8);
  }
  nhl::observer::SetAliased(alias);
  REX_STORE_U8(kLocalSlot, uint8_t(std::min(to, kSlots - 1)));
  if (gd) REX_STORE_U32(gd + 0xA4, std::min(to, kSlots - 1) + 1);
  REXLOG_INFO("[midjoin] this copy's game index {}{} -> {} ({})", from, aliased ? " (alias)" : "", to, why);
}

// The next player's slot in the merge: a leaver's (`reuse`), else a new one. A waiting spectator whose
// own index it is gives it up first.
uint32_t TakeSlot(PPCContext& ctx, uint8_t* base, uint32_t qm, int32_t reuse, const char* why) {
  const uint32_t count = REX_LOAD_U32(qm + kQmCount), index = reuse >= 0 ? uint32_t(reuse) : count;
  FeedForget(int32_t(index));
  if (!g_playing && !nhl::observer::IsAliased() && REX_LOAD_U8(kLocalSlot) == index)
    MoveOwnIndex(base, std::max(count, index + 1), why);
  if (reuse >= 0) ReopenSlot(ctx, base, qm, index);
  else AddSlot(ctx, base, qm);
  ++g_epoch;
  return index;
}

void NoteOwner(uint8_t relay_slot, const std::string& join) {
  const Join j = Parse(join);
  if (!j.set) return;
  REXLOG_INFO("[midjoin] relay slot {} is {}'s (team {} entry {})", relay_slot, j.name, j.team, j.entry);
  std::lock_guard lock(g_owner_mutex);
  g_owners[relay_slot] = j;
}

void ClearOwners() {
  std::lock_guard lock(g_owner_mutex);
  g_owners.clear();
}

// Not when the feeder reads the leaving: it reads up to 600 records ahead of the sim, which may have that
// player's hand-over still to make. Thrown away then, one who came and left inside that window was never
// seated here, as on every other copy, and this one drifted (run al1 2026-12-21).
void FeedForget(int32_t index) {
  std::erase_if(g_named, [&](const Other& o) { return o.slot == index; });
  if (g_unowned == index) g_unowned = -1;
  // Nor is it the announced join's. That one is told by position and name, and somebody who had played there before had
  // the same: this copy took their old slot for the one announced, waited for its hand-over for good, and never
  // got to its own join (run fc3 2026-12-22).
  if (g_slot == index && !g_given && !g_join.self) g_slot = -1;
}

bool FeedSkips(uint32_t index) { return g_frozen >= 0 && uint32_t(g_frozen) == index; }

uint32_t FeedEpoch() { return g_epoch; }

void JoinerStart(PPCContext& ctx, uint8_t* base, int32_t reuse) {
  // The relay places a joiner only after its copy said it is live ('J', g_ready_sent): a slot
  // that appears before then is someone else's. Run r24 2026-12-20: Player4, announced for the
  // seat a quitter left, replayed from the faceoff where the quitter had entered, took that
  // entry for its own, and never told the relay it was live.
  if (!g_join.self || g_playing || !g_ready_sent) return;
  const uint32_t qm = Qm(base), local = REX_LOAD_U32(kNhlLocal);
  if (!qm || !local) return;
  const uint32_t slot = reuse >= 0 ? uint32_t(reuse) : REX_LOAD_U32(qm + kQmCount);
  if (slot >= 12) {
    REXLOG_ERROR("[midjoin] no slot is left for this copy: not joining");
    return;
  }
  MoveOwnIndex(base, slot, reuse >= 0 ? "its turn is a leaver's index" : "its turn is the next index");
  g_frozen = int32_t(slot);
  if (reuse >= 0) ReopenSlot(ctx, base, qm, slot);
  else AddSlot(ctx, base, qm);
  REX_STORE_U8(local + 0x1C4 + 8 * slot, 1);
  g_own_team = int(g_join.team);
  nhl::live_score::SetSide(int(g_join.team));  // the match setup gives a spectator's copy none
  g_playing = true;
  REXLOG_INFO("[midjoin] this copy plays slot {} from here: its inputs go out", slot);
}

// Another joiner's slot: the checkpoint's join still to be handed over,
// if any, is its (Blaze announces one join at a time).
void NoteOther(uint32_t index) {
  if (!g_other.join.set || g_other.slot >= 0) {
    g_unowned = int32_t(index);  // decoded ahead of the restore that says whose it is (RepeatHandOvers)
    return;
  }
  g_other.slot = int32_t(index);
  REXLOG_INFO("[midjoin] game index {} is {}'s, whose hand-over the players had still to make", index, g_other.join.name);
}

int32_t FeedAdmit(PPCContext& ctx, uint8_t* base, uint8_t relay_slot, int32_t reuse) {
  const uint32_t qm = Qm(base);
  if (!qm) return -1;
  // On a spectator's copy an entry that is not its own join's is another joiner's, wherever in the
  // match it comes: before this copy's starting checkpoint (never its own: run r26 2026-12-20,
  // Player4 took a quitter's old entry for its own), during the catch-up, or live. It becomes a
  // slot on the record it entered on, as on the players' copies, so the game indices, the
  // checkpoint's valid slots and the hand-over's record all match theirs. (Until 2026-12-20 the
  // inputs before the starting checkpoint was loaded were thrown away: hundreds of records were
  // already decoded by then, and a second joiner's copy made the first one's hand-over 418
  // records late and split.)
  const bool own = g_join.set && g_join.self && g_frozen >= 0;
  Join owner;
  {
    std::lock_guard lock(g_owner_mutex);
    if (const auto it = g_owners.find(relay_slot); it != g_owners.end()) owner = it->second;
  }
  if (nhl::observer::On() && !own && owner.set) {
    const uint32_t index = TakeSlot(ctx, base, qm, reuse, "an earlier joiner has it");
    REXLOG_INFO("[midjoin] relay slot {} is game index {} from this tick: {}'s", relay_slot, index, owner.name);
    if (g_join.set && !g_join.self && !g_given && g_slot < 0 && g_join.text == owner.text)
      g_slot = int32_t(index);
    else
      g_named.push_back({owner, int32_t(index)});
    if (g_other.join.name == owner.name) g_other = Other{};
    return int32_t(index);
  }
  const bool others = nhl::observer::On() && !own &&
                      (!nhl::observer::JoinSettled() || !g_join.set || g_slot >= 0 ||
                       (g_other.join.set && g_other.slot < 0));
  if (others) {
    const uint32_t index = TakeSlot(ctx, base, qm, reuse, "an earlier joiner has it");
    REXLOG_INFO("[midjoin] relay slot {} is game index {}: another joiner's", relay_slot, index);
    NoteOther(index);
    return int32_t(index);
  }
  if (!g_join.set || g_slot >= 0) return -1;
  uint32_t index = 0;
  // The joiner's own copy already made its slot (JoinerStart); a copy that joined earlier admits
  // a later joiner's slot as any spectator does.
  if (g_join.self && g_frozen >= 0) {
    index = uint32_t(g_frozen);
    g_frozen = -1;
    ++g_epoch;
  } else {
    index = TakeSlot(ctx, base, qm, reuse, "another joiner takes it");
    // On the joiner's own copy before JoinerStart (it is still catching up) the entry is an
    // earlier joiner's, made after this copy's checkpoint: a slot like any, not the join's (runs
    // r24/r29: Player4 took a quitter's entry for its own).
    if (g_join.self) {
      REXLOG_INFO("[midjoin] relay slot {} is game index {}: an earlier joiner's", relay_slot, index);
      NoteOther(index);
      return int32_t(index);
    }
  }
  g_slot = int32_t(index);
  REXLOG_INFO("[midjoin] relay slot {} is game index {} from this tick", relay_slot, index);
  return g_slot;
}

void Reset() {
  g_any_joined = false;
  g_given_ms = 0;
  g_leftover_ms = 0;
  g_leftover_cleared = false;
  g_own_after = -1;
  g_row_set = g_given = g_ready_sent = false;
  g_playing = false;
  g_own_team = -1;
  g_slot = g_frozen = g_after_give = -1;
  g_unowned = -1;
  g_other = Other{};
  g_named.clear();
  g_count_floor = 0;
  ResetPros();
  if (!g_env_join) g_join = Join{};  // the next match's RSJOIN, when it has one
}

}  // namespace nhl::midjoin

// The QueueManager's input handler (r3 QM, r4 message {type, length, bytes}, r5 slot), from its
// one hook (online/client/diagnostics/probe.cpp, after the slot guard).
void nhl::midjoin::QmInput(PPCContext& ctx, uint8_t* base) {
  const uint32_t qm = ctx.r3.u32, msg = ctx.r4.u32, slot = ctx.r5.u32;
  const uint32_t type = REX_LOAD_U32(msg);
  if (type != 3 && type != 4 && type != 6) return __imp__sub_8313E540(ctx, base);
  // The joiner's copy, once in (whatever RSJOIN says since): its merge is its feeder's (the relay's
  // stream). Its own receive runs only for the link and its own consumed count; its rows include
  // its old spectator row (game index -1, which the handler would index with). A spectator that
  // has not joined: stock (run 11; dropping these made it drift at its live join, runs 8 and 9).
  if (g_playing) return;
  if (!g_join.set) return __imp__sub_8313E540(ctx, base);
  const uint32_t count = REX_LOAD_U32(qm + kQmCount);
  // A slot whose player left, while a join is out: its next player's.
  const bool reuse = slot < 12 && Closed(base, qm, slot);
  if (!reuse && (slot < count || slot >= 12)) return __imp__sub_8313E540(ctx, base);
  if (nhl::observer::On()) return;  // a spectator admits a slot in its feeder (FeedAdmit)
  if (g_seen_type != type) {
    g_seen_type = type;
    REXLOG_INFO("[midjoin] slot {} (not live): message type {} ({} bytes)", slot, type, REX_LOAD_U32(msg + 4));
  }
  // Not live yet: nothing but its first real input, which makes it live.
  if (type == 6 || (!reuse && slot != count) || g_slot >= 0 || REX_LOAD_U32(msg + 4) <= 1 || REX_LOAD_U32(qm + 4) == 1 ||
      !g_comm)
    return;
  // The row it was expected in stays free for the next one.
  if (reuse && g_row_set && g_row < 12) REX_STORE_U8(g_comm + kCommRows + 8 * g_row + 4, 0);

  // The other queues' records from earlier ticks. This tick's are in already for the live slots
  // whose relay slot comes before the new one's (the receive walks the relay slots in order).
  uint32_t row_new = 12, row_ref = 12, ref = 12;
  // The reference is another player's queue: this copy's own fills on its own clock (its input
  // builder), not one record per relay round.
  const uint32_t own = REX_LOAD_U8(kLocalSlot);
  for (uint32_t g = 0; g < count && ref == 12; ++g)
    if (g != own && int32_t(REX_LOAD_U32(qm + kQmSlots + 4 * g)) != -1) ref = g;
  for (uint32_t i = 0; i < 12; ++i) {
    if (!REX_LOAD_U8(g_comm + kCommRows + 8 * i + 4)) continue;
    const uint32_t index = REX_LOAD_U32(g_comm + kCommRows + 8 * i);
    if (index == slot) row_new = i;
    if (index == ref) row_ref = i;
  }
  const uint32_t ref_queue = ref < 12 ? REX_LOAD_U32(qm + kQmQueues + 4 * ref) : 0;
  uint32_t blanks = ref_queue ? Depth(base, ref_queue) : 0;
  if (row_ref < row_new && blanks) --blanks;

  if (reuse) ReopenSlot(ctx, base, qm, slot);
  else AddSlot(ctx, base, qm);
  const uint32_t queue = REX_LOAD_U32(qm + kQmQueues + 4 * slot);
  if (!queue) {
    REXLOG_ERROR("[midjoin] no queue for slot {}", slot);
    return;
  }
  for (uint32_t i = 0; i < blanks; ++i) {
    PPCContext c = Frame(ctx, base, 0x200);
    const uint32_t record = c.r1.u32 + 0x80;
    std::memset(REX_RAW_ADDR(record), 0, kRecord);
    REX_STORE_U8(record, 0xFC);
    REX_STORE_U8(record + 3, 2);
    REX_STORE_U8(record + 4, uint8_t(slot));
    c.r3.u64 = queue;
    c.r4.u64 = record;
    sub_8360B320(c, base);  // the queue's push (its vtable +0x14)
  }
  g_slot = int32_t(slot);
  REXLOG_INFO("[midjoin] slot {} is live: {} blank records before its first input (relay rows {} / {})", slot, blanks,
              row_new, row_ref);
  if (ref_queue)
    REXLOG_INFO("[midjoin] reference queue (slot {}): {}", ref, [&] {
      std::string s;
      for (uint32_t at = 0; at < 0x20; at += 4) s += fmt::format(" {:08X}", REX_LOAD_U32(ref_queue + at));
      return s + fmt::format(" read {}", REX_LOAD_U32(REX_LOAD_U32(ref_queue + 8)));
    }());
  __imp__sub_8313E540(ctx, base);
}

// Staging: the next record's flags and pads go to the input system.
extern "C" REX_FUNC(sub_8360E7D8) {
  __imp__sub_8360E7D8(ctx, base);
  Adopt(base);
  // The next joiner's looks: on his own copy while it still catches up, else once play has stopped.
  const bool next = g_join.set && !g_given;
  nhl::midjoin::DressPro(ctx, base, next ? fmt::format("{}:{}:{}", g_join.team, g_join.entry, g_join.name) : "", g_join.team,
                         next ? ProPlace(g_join.entry, SkaterNow(base, g_join.team, g_join.entry)) : 0, g_join.self || REX_LOAD_U32(0x83C1D220) != 4);
  if (g_join.set && (g_slot >= 0 || g_row_set) && REX_LOAD_U32(0x83C1D220) == 2) SkipGateLog(ctx, base);
  if (g_given && g_after_give >= 0 && ++g_after_give % 600 == 0) ControllerDump(base);
  // The joiner's copy: a timed EASHL screen left open while it spectated shows as 0x4000 (its timer
  // ran out) in its own flags at its first staging as a player. Its pad then gets A taps
  // (CloseLeftoverScreen), and 2.5 s later that 0x4000 is cleared, once, as the screen's own close
  // would have (it goes out in this copy's input), and with it the front end's own mark that a timed
  // screen is open (*0x83BCEB94 +160: the game clears it when everyone shows 0x4000, sub_829EE838). While
  // it is set START opens no pause menu: a joiner could not leave the match (run ch4).
  if (g_own_after >= 0 && g_playing) {
    ++g_own_after;
    const uint32_t local = REX_LOAD_U32(kNhlLocal), own = REX_LOAD_U8(kLocalSlot);
    const uint32_t at = local && own < 12 ? local + 448 + 8 * own : 0;
    const uint32_t front_end = REX_LOAD_U32(0x83BCEB94);
    const bool leftover = at && REX_LOAD_U8(at + 4) && (REX_LOAD_U32(at) & 0x4000);
    const bool timed = front_end && REX_LOAD_U8(front_end + 160);
    static int64_t first = 0;
    static bool warned = false;
    if (g_own_after == 1) first = NowMs(), warned = false;
    if (!warned && g_screen_up.load() && NowMs() - first > 8000) {
      if (NowMs() - first < 9000) REXLOG_WARN("[midjoin] a screen still covers this copy 8 s after the hand-over");
      warned = true;
    }
    if (g_own_after == 1 && (leftover || timed || g_screen_up.load()) && !g_leftover_ms.load()) {
      g_leftover_ms = NowMs();
      REXLOG_INFO("[midjoin] a screen left open from spectating: closing it (A taps)");
    }
    if (!g_leftover_cleared && g_leftover_ms.load() && NowMs() - g_leftover_ms.load() > 2500) {
      g_leftover_cleared = true;
      if (leftover) REX_STORE_U32(at, REX_LOAD_U32(at) & ~0x4000u);
      if (timed) REX_STORE_U8(front_end + 160, 0);
      REXLOG_INFO("[midjoin] the leftover screen's 0x4000 {}", leftover ? "cleared from this copy's own flags" : "already gone");
    }
  }
  // The joined copy's FE state after the hand-over (diagnosis: its EASHL pause panel, runs 63/65):
  // each change of the current game's sub-state (+0x2C, +0x30 the saved one), SITCOM and its own
  // input flags, for 1200 stagings.
  if (g_given && g_playing && g_after_give > 0 && g_after_give <= 1200) {
    static uint64_t last = ~0ull;
    const uint32_t game = REX_LOAD_U32(0x83BFE998);
    const uint32_t input = REX_LOAD_U32(kInputSystem);
    const uint32_t own = REX_LOAD_U8(kLocalSlot);
    const uint32_t sub = game ? REX_LOAD_U32(game + 0x2C) : 0xFF, saved = game ? REX_LOAD_U32(game + 0x30) : 0xFF;
    const uint32_t flags = input && own < 12 ? REX_LOAD_U32(input + 0x14 + 8 * own) : 0;
    const uint64_t now = (uint64_t(sub & 0xFF) << 40) | (uint64_t(saved & 0xFF) << 32) | flags;
    if (now != last) {
      last = now;
      REXLOG_INFO("[midjoin] fe after the hand-over ({} stagings): sub-state {} saved {} own slot {} flags {:08X}",
                  g_after_give, sub, saved, own, flags);
    }
  }
  if (g_given && g_after_give > 0 && (g_after_give <= 8 || g_after_give % 64 == 0) && g_after_give <= 512)
    SkaterWatch(base, fmt::format("{} stagings after", g_after_give).c_str());
  // NHL_MIDJOIN_LOCALDUMP=1 (rig diagnosis): the joiner's copy shows every indicator arrow grey,
  // a spectator's look. This copy's local state 300 stagings after the hand-over, to diff the
  // joiner's copy against a player's of the same team: NhlLocal, gd and each local controller.
  static const bool local_dump = [] {
    const char* v = std::getenv("NHL_MIDJOIN_LOCALDUMP");
    return v && *v == '1';
  }();
  if (local_dump && g_given && g_after_give == 300) {
    auto hex = [&](uint32_t at, uint32_t n) {
      std::string s;
      for (uint32_t i = 0; at && i < n; ++i) s += fmt::format("{:02x}", REX_LOAD_U8(at + i));
      return s;
    };
    const uint32_t local = REX_LOAD_U32(kNhlLocal), gd = REX_LOAD_U32(kGameData);
    REXLOG_INFO("[midjoin] localdump slot {} NhlLocal {:08X}: {}", REX_LOAD_U8(kLocalSlot), local, hex(local, 0x800));
    REXLOG_INFO("[midjoin] localdump gd {:08X}: {}", gd, hex(gd, 0x200));
    const uint32_t input = REX_LOAD_U32(kInputSystem);
    for (uint32_t k = input ? REX_LOAD_U32(input) : 0, n = 0; k && n < 16; k = REX_LOAD_U32(k + 4), ++n)
      REXLOG_INFO("[midjoin] localdump controller {:08X} (+0x54 {:08X}): {}", k, REX_LOAD_U32(k + 0x54), hex(k, 0x100));
    // The indicator arrows' user list (sub_83665BC0): the manager *0x83B6DDE8, its vtable +112
    // gives {u32 count, then 12-byte entries: +8 skater index, +9 colour index << 3, +10 flags}.
    if (const uint32_t manager = REX_LOAD_U32(0x83B6DDE8)) {
      PPCContext c = Frame(ctx, base);
      c.r3.u64 = manager;
      const uint32_t fn = REX_LOAD_U32(REX_LOAD_U32(manager) + 112);
      {
        PPCContext& ctx = c;
        REX_CALL_INDIRECT_FUNC(fn);
      }
      const uint32_t list = c.r3.u32;
      const uint32_t n = list ? std::min<uint32_t>(REX_LOAD_U32(list), 16) : 0;
      REXLOG_INFO("[midjoin] localdump users {:08X} ({:08X}) count {}: {}", manager, list, n, hex(list, 4 + 12 * n));
    }
  }
  // As the players' copies did on this record. True once made.
  auto give_other = [&](const Other& other) {
    const uint32_t input = REX_LOAD_U32(kInputSystem);
    if (!input || !REX_LOAD_U8(input + 0x14 + 8 * uint32_t(other.slot) + 4)) return false;
    // Give works on the announced join, put back after.
    const Join join = g_join;
    const int32_t slot = g_slot, after = g_after_give;
    const bool given = g_given;
    const int64_t given_ms = g_given_ms;
    g_join = other.join;
    g_slot = other.slot;
    g_repeat_quiet = !g_playing;  // a joiner's copy that plays tells of it as any player's
    Give(ctx, base);
    g_repeat_quiet = false;
    g_join = join;
    g_slot = slot;
    g_after_give = after;
    g_given = given;
    g_given_ms = given_ms;
    return true;
  };
  if (g_other.join.set && g_other.slot >= 0 && give_other(g_other)) g_other = Other{};
  std::erase_if(g_named, give_other);
  if (!g_join.set || g_given || g_slot < 0) return;
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  if (input && REX_LOAD_U8(input + 0x14 + 8 * uint32_t(g_slot) + 4)) Give(ctx, base);
}

// The indicator arrows over the humans' skaters (r3 the HUD element): each user in the list the
// manager *0x83B6DDE8 gives (its vtable +112: {u32 count, 12-byte entries: +8 skater object index,
// +9 colour index << 3}) gets its colour's arrow; the colours come from the lineup entries
// (kEntryId, Give). Called by the hook of sub_83665BC0 (name_tag_hooks.cpp) in place of the original.
namespace {
uint32_t ArrowList(PPCContext& ctx, uint8_t* base, uint32_t manager) {
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = manager;
  const uint32_t fn = REX_LOAD_U32(REX_LOAD_U32(manager) + 112);
  {
    PPCContext& ctx = c;
    REX_CALL_INDIRECT_FUNC(fn);
  }
  return c.r3.u32;
}
}  // namespace

void nhl::midjoin::DrawArrows(PPCContext& ctx, uint8_t* base, void (*draw)(PPCContext&, uint8_t*)) {
  // After a hand-over, every copy logs the list now and then (skater object, colour index), so the
  // joined copy's arrows can be checked against a player's.
  static uint32_t draws = 0;
  if (g_after_give >= 0 && ++draws % 1800 == 1) {
    if (const uint32_t m = REX_LOAD_U32(0x83B6DDE8)) {
      const uint32_t l = ArrowList(ctx, base, m);
      const uint32_t k = l ? std::min<uint32_t>(REX_LOAD_U32(l), 12) : 0;
      std::string text;
      for (uint32_t i = 0; i < k; ++i)
        text += fmt::format(" {}:{}", REX_LOAD_U8(l + 4 + 12 * i + 8), int(REX_LOAD_U8(l + 4 + 12 * i + 9) >> 3));
      REXLOG_INFO("[midjoin] arrows (skater:colour, 31 unset){}{}", text, g_playing ? " (joined copy)" : "");
    }
  }
  const int team = g_playing.load(std::memory_order_relaxed) ? g_own_team.load(std::memory_order_relaxed) : -1;
  if (team < 0) return draw(ctx, base);
  // The draw greys an arrow whose skater's team (objects 0-19 home) is not the HUD's own team
  // (sub_83612ED8: *(*(*(hud + 144) + 116) + 6744), tested at 0x83665FD4 when the indicator
  // setting asks for it). A copy that started as a spectator never had a team there, so every
  // arrow was grey, its own too (rig run 73). For the draw it is the joiner's team.
  const uint32_t hud = ctx.r3.u32;
  const uint32_t holder = hud ? REX_LOAD_U32(hud + 144) : 0;
  const uint32_t user = holder ? REX_LOAD_U32(holder + 116) : 0;
  const uint32_t was_team = user ? REX_LOAD_U32(user + 6744) : 0;
  if (user) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
      REXLOG_INFO("[midjoin] arrows: the HUD's team was {}, drawn as the joiner's {}", int32_t(was_team), team);
    REX_STORE_U32(user + 6744, uint32_t(team));
  }
  draw(ctx, base);
  if (user) REX_STORE_U32(user + 6744, was_team);
}

