// Test events for the rigs (see shared/diagnostics/test_events.h).
#include "shared/diagnostics/test_events.h"
#include "online/client/spectating/observer.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/diagnostics/trajectory_body.h"
#include "online/client/netplay/sim_pass.h"
#include "shared/gameplay/skater_state.h"

namespace nhl {
namespace test_events {
namespace {

constexpr uint32_t kPuck = 0x83C1D274;     // u32: the puck object
constexpr uint32_t kObjects = 0x83C1D318;  // u32[40]: players by object index; 18, 38 the starting goalies
constexpr uint32_t kBodyOffset = 0x20;     // object: u32 trajectory body
// The game state (sub_8335EC80 writes it from the game time): +426 i16 the seconds left in the period.
constexpr uint32_t kGameState = 0x83C87508;
constexpr uint32_t kClockLeft = kGameState + 426;
// Match the live goal plane, including the shorter Arcade Threes rink.
constexpr uint32_t kGoalLine = 0x83C97D40;

enum class Op { kGoalHome, kGoalAway, kGoalUser, kEnd, kLog, kReentry, kMinor, kMinorCenter, kPenaltyWhistle, kPenaltyShotHome, kPenaltyShotAway, kNextPeriod };
struct Event {
  uint32_t tick;
  Op op;
  uint32_t infraction = 7;
  int team = -1;
};

std::vector<Event> Parse() {
  std::vector<Event> v;
  const char* e = std::getenv("NHL_TEST_EVENTS");
  std::string s = e ? e : "";
  size_t at = 0;
  while (at < s.size()) {
    size_t end = s.find_first_of(",;", at);  // ';' too: rig -Env lists split on ','
    if (end == std::string::npos) end = s.size();
    const std::string item = s.substr(at, end - at);
    at = end + 1;
    const size_t colon = item.find(':');
    if (colon == std::string::npos) continue;
    const uint32_t tick = uint32_t(std::strtoul(item.c_str(), nullptr, 10));
    std::string op = item.substr(colon + 1);
    int team = -1;
    if (op.starts_with("minor:") && (op.ends_with(":home") || op.ends_with(":away"))) {
      team = op.ends_with(":home") ? 0 : 1;
      op.resize(op.size() - 5);
    }
    if (op == "goal:home") v.push_back({tick, Op::kGoalHome});
    else if (op == "goal:away") v.push_back({tick, Op::kGoalAway});
    else if (op == "goal:user") v.push_back({tick, Op::kGoalUser});
    else if (op == "end") v.push_back({tick, Op::kEnd});
    else if (op == "log") v.push_back({tick, Op::kLog});
    else if (op == "minor") v.push_back({tick, Op::kMinor, 7, team});
    else if (op == "minor:tripping") v.push_back({tick, Op::kMinor, 26, team});
    else if (op == "minor:hooking") v.push_back({tick, Op::kMinor, 17, team});
    else if (op == "minor:holding") v.push_back({tick, Op::kMinor, 15, team});
    else if (op == "minor:holding-stick") v.push_back({tick, Op::kMinor, 16, team});
    else if (op == "minor:holding-alt") v.push_back({tick, Op::kMinor, 20, team});
    else if (op == "minor:high-sticking") v.push_back({tick, Op::kMinor, 14, team});
    else if (op == "minor:center") v.push_back({tick, Op::kMinorCenter, 7, team});
    else if (op == "next-period") v.push_back({tick, Op::kNextPeriod});
    else if (op == "penalty-shot:home") v.push_back({tick, Op::kPenaltyShotHome});
    else if (op == "penalty-shot:away") v.push_back({tick, Op::kPenaltyShotAway});
    else if (op == "penalty-whistle") v.push_back({tick, Op::kPenaltyWhistle});
    else if (op == "reentry") v.push_back({tick, Op::kReentry});
    else REXLOG_WARN("[test-events] unknown op '{}'", op);
  }
  if (!v.empty()) REXLOG_INFO("[test-events] {} event(s) from NHL_TEST_EVENTS={}", v.size(), s);
  return v;
}

const std::vector<Event>& Events() {
  static const std::vector<Event> v = Parse();
  return v;
}

int g_period_cap = 0;
bool g_goal_seen = false;

float F(uint8_t* base, uint32_t va) { return std::bit_cast<float>(REX_LOAD_U32(va)); }
void SetF(uint8_t* base, uint32_t va, float f) { REX_STORE_U32(va, std::bit_cast<uint32_t>(f)); }

uint32_t Body(uint8_t* base, uint32_t object) {
  if (!object) return 0;
  const uint32_t body = REX_LOAD_U32(object + kBodyOffset);
  return body && nhl::trajectory::BodySize(REX_LOAD_U32(body)) ? body : 0;
}

bool Pos(uint8_t* base, uint32_t object, float out[3]) {
  const uint32_t body = Body(base, object);
  if (!body) return false;
  for (uint32_t i = 0; i < 3; ++i) out[i] = F(base, body + nhl::trajectory::kPosition + 4 * i);
  return std::isfinite(out[0]) && std::isfinite(out[2]);
}

void LogPositions(uint8_t* base, uint32_t tick) {
  float p[3], g0[3], g1[3];
  const bool puck = Pos(base, REX_LOAD_U32(kPuck), p), a = Pos(base, REX_LOAD_U32(kObjects + 4 * 18), g0),
             b = Pos(base, REX_LOAD_U32(kObjects + 4 * 38), g1);
  REXLOG_INFO("[test-events] tick {}: puck {} ({:.2f},{:.2f},{:.2f}) home G {} ({:.2f},{:.2f}) away G {} ({:.2f},{:.2f})",
              tick, puck, p[0], p[1], p[2], a, g0[0], g0[2], b, g1[0], g1[2]);
}

// The team scores: a shot. The puck is put 0.25 m in front of the other team's goal line (the end its
// goalie stands at), 0.6 m off centre beside him and 0.4 m up, moving into the net at 20 m/s, so the
// next physics step carries it over the line and the game's own goal check counts it (a puck put
// already over the line is not a goal: the check looks for the crossing).
bool PlaceShot(uint8_t* base, int team, bool reentry = false) {
  const uint32_t puck_body = Body(base, REX_LOAD_U32(kPuck));
  float g[3];
  if (!puck_body || !Pos(base, REX_LOAD_U32(kObjects + 4 * (team == 0 ? 38 : 18)), g)) return false;
  const float sign = g[2] < 0 ? -1.0f : 1.0f;
  const uint32_t pos = puck_body + nhl::trajectory::kPosition, prev = puck_body + 0x40,
                 vel = puck_body + nhl::trajectory::kVelocity;
  // A re-entry starts just outside the blue line with attackers still deep.
  // Let the rules engine decide the warning, whistle and tag-up normally.
  const float x = reentry ? 9.f : (g[0] > 0 ? -0.6f : 0.6f);
  const float z = sign * (reentry ? 6.f : F(base, kGoalLine) - 0.25f);
  SetF(base, prev + 0, x);
  SetF(base, prev + 4, 0.4f);
  SetF(base, prev + 8, z - sign * 0.3f);
  SetF(base, pos + 0, x);
  SetF(base, pos + 4, 0.4f);
  SetF(base, pos + 8, z);
  SetF(base, vel + 0, 0.0f);
  SetF(base, vel + 4, 0.0f);
  SetF(base, vel + 8, sign * (reentry ? .8f : 20.f));
  return true;
}

}  // namespace

namespace {
// A minor through the rules, on a skater of the specified team (default: without possession): the first from `from` in its on-ice list
// (goalie, defence, LW, C, RW).
void CallMinor(PPCContext& ctx, uint8_t* base, unsigned from, uint32_t infraction = 7, int side = -1) {
  const uint32_t owner = REX_LOAD_U32(REX_LOAD_U32(kPuck) + 180);
  const uint32_t team = side < 0 ? (owner < 20 ? 1 : 0) : uint32_t(side);
  const uint32_t club = REX_LOAD_U32(0x83C1D26C + 4 * team);
  if (!club || REX_LOAD_U8(skaters::kPenaltyBox + 2168)) return;
  for (unsigned i = from; i < 7; ++i) {
    const uint32_t player = REX_LOAD_U32(club + 424 + 4 * i);
    if (!player || !Body(base, player)) continue;
    const PPCContext saved = ctx;
    sub_8346F7E8(ctx, base);
    ctx.r4.u64 = player;
    if (infraction == 7) {
      sub_83488270(ctx, base);
    } else {
      // Equivalent to sub_83488270 with its hardcoded delay-of-game
      // replaced. Let the game choose the gesture and penalty replay.
      const auto rules = ctx.r3.u32;
      ctx.r1.u32 -= 176;
      const auto info = ctx.r1.u32 + 80;
      ctx.r3.u64 = info;
      sub_8330B3B0(ctx, base);
      REX_STORE_U8(info + 36, REX_LOAD_U8(player + 57));
      ctx.r3.u64 = rules;
      ctx.r4.u64 = player;
      ctx.r5.u64 = 0;
      ctx.r6.u64 = 1;
      ctx.r7.u64 = infraction;
      ctx.r8.u64 = info;
      ctx.r9.u64 = 1;
      sub_83485BD0(ctx, base);
    }
    ctx = saved;
    REXLOG_INFO("[test-events] record {}: minor on team {}, skater {}, pending {}", nhl::probe::StreamIndex(), team, i,
                unsigned(REX_LOAD_U8(skaters::kPenaltyBox + 2168)));
    return;
  }
}

// A penalty shot through the rules: the team's centre takes it, for a foul by the other team's first defender.
bool CallPenaltyShot(PPCContext& ctx, uint8_t* base, uint32_t team) {
  const uint32_t club = REX_LOAD_U32(0x83C1D26C + 4 * team), other = REX_LOAD_U32(0x83C1D26C + 4 * (1 - team));
  const uint32_t shooter = club ? REX_LOAD_U32(club + 424 + 4 * 4) : 0, offender = other ? REX_LOAD_U32(other + 424 + 4) : 0;
  if (!Body(base, shooter) || !Body(base, offender)) return false;
  const PPCContext saved = ctx;
  sub_8346F7E8(ctx, base);  // the rules
  ctx.r4.u64 = offender;
  sub_83488270(ctx, base);  // the foul itself
  ctx = saved;
  sub_8346F7E8(ctx, base);
  // Their record of the shot to come: the foul, that there is one, who takes it and who fouled him.
  constexpr uint32_t kShot = 0x83C85EE0;
  REX_STORE_U8(kShot + 67, 7);
  REX_STORE_U8(kShot + 68, 1);
  REX_STORE_U32(kShot + 80, shooter);
  REX_STORE_U32(kShot + 84, offender);
  REX_STORE_U32(kGameState + 4, shooter);  // who the setup (sub_833C2240) puts at centre ice
  ctx.r4.u64 = shooter;
  ctx.r5.u64 = offender;
  ctx.r6.u64 = 7;  // the foul, as CallMinor's
  sub_83485F90(ctx, base);
  ctx = saved;
  REXLOG_INFO("[test-events] penalty shot for team {}, player {}", team, int8_t(REX_LOAD_U8(shooter + 57)));
  return true;
}

void Whistles(PPCContext& ctx, uint8_t* base) {
  static const uint32_t every = [] { const char* v = std::getenv("NHL_TEST_WHISTLE"); return v ? uint32_t(std::atoi(v)) : 0u; }();
  static int last = 0;
  static bool was_live = false;
  if (!every) return;
  const bool live = REX_LOAD_U32(kPuck) && ReadPlayState(base).live();
  if (std::exchange(was_live, live) != live) REXLOG_INFO("[test-events] record {}: play is {}", nhl::probe::StreamIndex(), live ? "live" : "stopped");
  const int clock = int16_t(REX_LOAD_U16(kClockLeft));
  // NHL_TEST_WHISTLE_MINOR=1: three seconds before each whistle a minor on a skater without the puck, another each time.
  static const bool minors = [] { const char* v = std::getenv("NHL_TEST_WHISTLE_MINOR"); return v && *v == '1'; }();
  if (const int was = std::exchange(last, clock); !live || clock >= was || clock <= 0) return;
  if (minors && clock % int(every) == 3) CallMinor(ctx, base, 1 + unsigned(clock / int(every)) % 6);
  if (clock % int(every)) return;
  const PPCContext saved = ctx;
  sub_8346F7E8(ctx, base);  // the rules
  // 3, a penalty's stoppage, takes up the last penalty of the match again, which a copy that joined since does not
  // know: its skaters moved a last bit differently until the next faceoff. So only with one to call.
  ctx.r4.u64 = REX_LOAD_U8(skaters::kPenaltyBox + 2168) ? 3 : 7;
  ctx.r5.u64 = 0;
  sub_83481038(ctx, base);
  ctx = saved;
  REXLOG_INFO("[test-events] record {}: whistle, {} s left", nhl::probe::StreamIndex(), clock);
}
}  // namespace

// NHL_TEST_GOALS=1100:home;900:away: a shot in each of the three seconds from there. By the period clock alone, so a
// copy that joined later makes it too (the schedule below runs on the starters' copies only).
void Goals(uint8_t* base) {
  static const std::vector<std::pair<int, int>> at = [] {
    std::vector<std::pair<int, int>> v;
    const char* e = std::getenv("NHL_TEST_GOALS");
    for (std::string s = e ? e : ""; !s.empty();) {
      const size_t end = s.find(';');
      const std::string item = s.substr(0, end);
      v.emplace_back(std::atoi(item.c_str()), item.ends_with(":away") ? 1 : 0);
      s = end == std::string::npos ? "" : s.substr(end + 1);
    }
    return v;
  }();
  static int last = 0;
  if (at.empty()) return;
  const int clock = int16_t(REX_LOAD_U16(kClockLeft));
  if (std::exchange(last, clock) <= clock || !REX_LOAD_U32(kPuck) || !ReadPlayState(base).live()) return;
  for (const auto& [from, team] : at)
    if (clock <= from && clock > from - 3 && PlaceShot(base, team))
      REXLOG_INFO("[test-events] record {}: shot by {}, {} s left", nhl::probe::StreamIndex(), team ? "away" : "home", clock);
}

// What a human's skater does in the 110 A ticks after a goal: +144 his state (24: a celebration of the player's own may
// come, until sub_833A6AE8 starts the automatic one, never while he holds a trigger), +92 -> +48 the action he is in (50: the
// automatic one), +80 -> +76 -> +4 -> +0 the animation state (54-59: a celebration of the player's own, sub_834E9E28), and
// his controller's current record as the game reads it (sub_8351DC98: buttons, sticks, triggers). A line each time one changes.
uint32_t g_since_goal = 1000;
void WatchCelebrations(PPCContext& ctx, uint8_t* base) {
  static uint32_t last[40][7];
  if (g_since_goal > 110) return;
  const auto at = [&](uint32_t p, uint32_t o) { return p ? REX_LOAD_U32(p + o) : 0u; };
  for (uint32_t i = 0; i < 40; ++i) {
    const uint32_t player = REX_LOAD_U32(kObjects + 4 * i);
    if (!player || int8_t(REX_LOAD_U8(player + 0x22C)) < 0) continue;
    const PPCContext saved = ctx;
    ctx.r3.u64 = player;
    sub_8351DC98(ctx, base);
    const uint32_t pad = ctx.r3.u32;
    ctx = saved;
    const uint32_t record = pad ? pad + 20 + 16 * (REX_LOAD_U32(pad + 16) & 1) : 0;
    const uint32_t now[7] = {at(player, 144), at(at(player, 92), 48), at(at(at(at(player, 80), 76), 4), 0),
                             at(record, 0), at(record, 4), at(record, 8), at(record, 12)};
    if (g_since_goal && !std::memcmp(now, last[i], sizeof(now))) continue;
    std::memcpy(last[i], now, sizeof(now));
    REXLOG_INFO("[test-events] goal +{} ticks: controller {}'s player {}: state {} action {} anim {} pad {:08X} {:08X} {:08X} {:08X}", g_since_goal,
                int8_t(REX_LOAD_U8(player + 0x22C)), i, now[0], now[1], now[2], now[3], now[4], now[5], now[6]);
  }
  ++g_since_goal;
}

void InATick(PPCContext& ctx, uint8_t* base) {
  Whistles(ctx, base);
  Goals(base);
}

std::atomic<bool> g_chase{false};
void SetStick(const std::string& mode) { g_chase = mode == "chase"; }

// The scripted pad's stick and pass button, packed: x, y (int16), pass.
std::atomic<uint64_t> g_stick{0};
void MoveStick(uint8_t* base) {
  if (!g_chase.load(std::memory_order_relaxed)) return;
  static uint32_t rng = 0x9E3779B9u, tick = 0, until = 0;
  static float way[16][2] = {};
  static float x = 0, y = 0;
  static bool follow = false, pass = false;
  const uint32_t puck = REX_LOAD_U32(kPuck);
  float p[3], own[3];
  if (!puck || !ReadPlayState(base).live() || !Pos(base, puck, p)) {
    g_stick = 0;
    return;
  }
  const auto random = [] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return float(rng >> 8) / 16777216.0f; };
  ++tick;
  if (tick >= until) {
    const float angle = 6.2832f * random();
    until = tick + 12 + uint32_t(48 * random());
    x = std::cos(angle), y = std::sin(angle);
    follow = random() < 0.5f;
    pass = random() < 0.15f;
  }
  float* const late = way[tick % 16];
  float sx = x, sy = y;
  if (follow) sx = late[0], sy = late[1];
  for (uint32_t i = 0; i < 40; ++i) {
    const uint32_t player = REX_LOAD_U32(kObjects + 4 * i);
    if (!player || int8_t(REX_LOAD_U8(player + 0x22C)) < 0 || !Pos(base, player, own)) continue;
    const float dx = p[0] - own[0], dz = p[2] - own[2], d = std::sqrt(dx * dx + dz * dz) + 0.01f;
    late[0] = dx / d, late[1] = dz / d;
    break;
  }
  const auto axis = [](float v) { return uint64_t(uint16_t(int16_t(32000.0f * std::clamp(v, -1.0f, 1.0f)))); };
  g_stick = 1ull << 40 | uint64_t(pass) << 32 | axis(sx) << 16 | axis(sy);
}

bool Stick(int16_t* x, int16_t* y, bool* pass) {
  const uint64_t v = g_stick.load(std::memory_order_relaxed);
  if (!v) return false;
  *x = int16_t(v >> 16 & 0xFFFF), *y = int16_t(v & 0xFFFF), *pass = v >> 32 & 1;
  return true;
}

void AfterATick(PPCContext& ctx, uint8_t* base) {
  MoveStick(base);
  // A copy that came in later counts its own ticks: what the others made happen it has from the checkpoint.
  if (nhl::observer::On()) return;
  const auto& events = Events();
  if (events.empty()) return;
  static uint32_t puck_object = 0, tick = 0;
  static size_t next = 0;
  static uint32_t tries = 0;
  const uint32_t puck = REX_LOAD_U32(kPuck);
  if (puck != puck_object) {  // a new match (or none): the schedule starts over
    puck_object = puck;
    tick = 0;
    next = 0;
    tries = 0;
    g_period_cap = 0;
    if (puck) REXLOG_INFO("[test-events] match start: schedule armed");
  }
  if (!puck) return;
  WatchCelebrations(ctx, base);
  // The schedule runs on live-play A ticks: the play state is sim state, so every copy of an online
  // match counts the same ticks (A ticks from the puck's creation differed by a few between copies).
  const bool live = ReadPlayState(base).live();
  if (live) ++tick;
  // "end": every period from then on has 1 s left (also each new one: PeriodCap caps its length).
  if (g_period_cap > 0 && int16_t(REX_LOAD_U16(kClockLeft)) > g_period_cap) REX_STORE_U16(kClockLeft, uint16_t(g_period_cap));
  static bool period_ends = false;
  if (period_ends && !live) period_ends = false;
  if (period_ends && int16_t(REX_LOAD_U16(kClockLeft)) > 1) REX_STORE_U16(kClockLeft, 1);
  while (next < events.size() && tick >= events[next].tick) {
    const Event& e = events[next];
    if (e.op == Op::kMinor || e.op == Op::kMinorCenter) {
      if (!live) break;
      // Use the rules path so presentation receives the penalty event
      // and offender, not just a new penalty-box entry. By default pick a skater
      // from the team without possession for a delayed call.
      CallMinor(ctx, base, e.op == Op::kMinorCenter ? 4 : 1, e.infraction, e.team);
      ++next;
      continue;
    }
    if (e.op == Op::kNextPeriod) {
      if (!live) break;
      period_ends = true;
      REXLOG_INFO("[test-events] tick {}: this period ends", tick);
      ++next;
      break;
    }
    if (e.op == Op::kPenaltyShotHome || e.op == Op::kPenaltyShotAway) {
      if (!live || !CallPenaltyShot(ctx, base, e.op == Op::kPenaltyShotAway)) break;
      ++next;
      break;
    }
    if (e.op == Op::kPenaltyWhistle) {
      // Use the game's penalty stoppage (8348824C). A whistle alone must
      // never invent an offender or change the strength on the ice.
      if (live && REX_LOAD_U8(skaters::kPenaltyBox + 2168)) {
        const PPCContext saved = ctx;
        sub_8346F7E8(ctx, base);
        ctx.r4.u64 = 3;
        ctx.r5.u64 = 0;
        sub_83481038(ctx, base);
        ctx = saved;
        REXLOG_INFO("[test-events] tick {}: penalty whistle", tick);
      } else {
        REXLOG_WARN("[test-events] tick {}: no live delayed penalty to whistle", tick);
      }
      ++next;
      break;
    }
    if (e.op == Op::kReentry) {
      if (!live) break;
      if (PlaceShot(base, 0, true)) REXLOG_INFO("[test-events] tick {}: home zone re-entry", tick);
      ++next;
      continue;
    }
    if (e.op == Op::kLog) {
      LogPositions(base, tick);
      ++next;
      continue;
    }
    if (e.op == Op::kEnd) {
      g_period_cap = 1;
      REXLOG_INFO("[test-events] tick {}: end: {} s left in the period, every period 1 s from now",
                  tick, int16_t(REX_LOAD_U16(kClockLeft)));
      ++next;
      continue;
    }
    // A goal: only in live play; put the puck in each tick until the goal handler runs.
    // goal:user: once a skater someone plays has the puck, so he is the scorer (+180 the carrier's index, +0x22C
    // his controller).
    static int user_team = 0;
    if (e.op == Op::kGoalUser && tries == 0) {
      const uint32_t owner = REX_LOAD_U32(puck + 180);
      const uint32_t player = owner < 40 ? REX_LOAD_U32(kObjects + 4 * owner) : 0;
      if (!live || !player || int8_t(REX_LOAD_U8(player + 0x22C)) < 0) break;
      user_team = owner < 20 ? 0 : 1;
      REXLOG_INFO("[test-events] tick {}: controller {}'s player {} has the puck: he scores", tick,
                  int8_t(REX_LOAD_U8(player + 0x22C)), owner);
    }
    const int team = e.op == Op::kGoalUser ? user_team : e.op == Op::kGoalHome ? 0 : 1;
    if (tries == 0) g_goal_seen = false;
    if (g_goal_seen) {
      REXLOG_INFO("[test-events] tick {}: goal by {} counted after {} tick(s)", tick, team ? "away" : "home", tries);
      ++next;
      tries = 0;
      continue;
    }
    if (!live) break;
    if (tries == 0) LogPositions(base, tick);
    if (++tries > 200) {
      REXLOG_WARN("[test-events] tick {}: goal by {} not counted after 10 shots; skipped", tick,
                  team ? "away" : "home");
      LogPositions(base, tick);
      ++next;
      tries = 0;
      continue;
    }
    // One shot every 20 ticks (the shot needs a few ticks to cross and be counted).
    if ((tries - 1) % 20 != 0) break;
    if (!PlaceShot(base, team)) REXLOG_WARN("[test-events] tick {}: no puck or goalie to place a goal", tick);
    break;
  }
}

static int g_pause_left = 0;  // A ticks, one a record while the match stands still

void AtFaceoff(uint8_t* base) {
  static const int at = [] { const char* v = std::getenv("NHL_TEST_FACEOFF_PAUSE"); return v ? std::atoi(v) : 0; }();
  static int seen = 0;
  const uint32_t game = REX_LOAD_U32(0x83BFE998);
  if (!at || !game || ++seen != at) return;
  REX_STORE_U32(game + 0x30, 3);  // the sub-state asked for, taken at the next A tick
  g_pause_left = 740;             // as long as in game 13621
  REXLOG_INFO("[test-events] record {}: pause at faceoff {}", nhl::probe::StreamIndex(), at);
}

void AtLatch(uint8_t* base, uint32_t game) {
  if (!g_pause_left || --g_pause_left) return;
  REX_STORE_U32(game + 0x30, REX_LOAD_U32(game + 0x38));
  REXLOG_INFO("[test-events] record {}: the pause ends", nhl::probe::StreamIndex());
}

void OnGoalHandler() {
  g_goal_seen = true;
  g_since_goal = 0;
}

int PeriodCap() { return g_period_cap; }

}  // namespace test_events
}  // namespace nhl
