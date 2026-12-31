// EASHL uses the joined game's replicated club format. Offline Threes
// activates these rules once both lineups are confirmed.
#include "shared/gameplay/arcade_threes.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>

#include <rex/hook.h>
#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/gameplay/threes_score.h"
#include "offline/threes/lineup.h"
#include "shared/runtime/guest_memory.h"
#include "online/client/match/match_rules.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/diagnostics/trajectory_body.h"

REX_EXTERN(__imp__sub_83619A68);
REX_EXTERN(__imp__sub_8358C8C8);
REX_EXTERN(__imp__sub_83481520);
REX_EXTERN(__imp__sub_83486FD0);
REX_EXTERN(__imp__sub_833DBA28);
REX_EXTERN(__imp__sub_83405FD0);
REX_EXTERN(__imp__sub_8289F930);
REX_EXTERN(__imp__sub_833CFBE0);
REX_EXTERN(__imp__sub_83481038);
REX_EXTERN(__imp__sub_83409958);
REX_EXTERN(__imp__sub_83514D50);
REX_EXTERN(__imp__sub_83582C90);
REX_EXTERN(__imp__sub_833DCFD8);
REX_EXTERN(__imp__sub_8338F6B0);
REX_EXTERN(__imp__sub_833C0888);
REX_EXTERN(__imp__sub_83410268);
REX_EXTERN(__imp__sub_834106F8);

namespace {
// 170 by 75 feet. Move both nets and boards 15 feet toward centre.
using nhl::arcade::kWidth;
using nhl::arcade::kLength;
constexpr float kSideInset = (25.908f - kWidth) / 2;
constexpr float kEndInset = (60.96f - kLength) / 2;

// The guest statically initializes separate copies of the end plane and goal
// line per translation unit (e.g. 8384B830 and 8384B870). The live rink
// builder alone doesn't update the copies read by physics, AI and officials.
constexpr uint32_t kEnds[] = {
    0x83BB871C, 0x83BE0010, 0x83BE0014, 0x83C1E964, 0x83C308D0, 0x83C624B8, 0x83C70F84,
    0x83C72958, 0x83C85BB8, 0x83C8A16C, 0x83C92818, 0x83C95324, 0x83CB5860,
    // Skater and hit reactions, corner geometry (8359E7F0), movement
    // (835CF688), pathing and board occlusion (83658D50 and 83665BC0).
    0x83CBDBC4, 0x83CC88A8, 0x83CD22FC, 0x83CD3E1C, 0x83CD542C, 0x83CE14A4,
    0x83CF3D5C, 0x83CF652C, 0x83D24F84, 0x83D254D4, 0x83D25968, 0x83D2FD88, 0x83D3083C};
constexpr uint32_t kGoals[] = {
    0x83BC42D0, 0x83BEEE78, 0x83C21854, 0x83C2F30C, 0x83C41F34, 0x83C6C3DC,
    0x83C77AA8, 0x83C826F4, 0x83C8801C, 0x83C8F28C, 0x83C9323C, 0x83C97D40,
    0x83CA9E84, 0x83CB3EA0, 0x83CB953C, 0x83CC211C, 0x83CC6AB4, 0x83CCE838,
    0x83CD341C, 0x83CDC754, 0x83CEF324, 0x83CF4C14, 0x83CF8494, 0x83D25028};
// The movement predictor (83386A38), skater targets (834F1F90, 8353F760)
// and trajectory queries (835BC3A8, 835E2BD0) compute their own end planes
// from full-length presets. Each copy has the NHL width eight bytes earlier.
constexpr uint32_t kRinkLengths[] = {
    0x83AC8AA4, 0x83ABBC2C, 0x83AE0E4C, 0x83AE4E34, 0x83AE83F0, 0x83AF2F7C,
    0x83AFC1D4, 0x83B020BC, 0x83B10038, 0x83B13258, 0x83B13EFC};
std::array<uint32_t, std::size(kEnds) + std::size(kGoals) + 2 * std::size(kRinkLengths)> saved{};
// 8383D818 initializes gDisableStickBoards. 83412C40 uses the live byte
// to mask out stick contact with the boards, independently of body contact.
constexpr uint32_t kDisableStickBoards = 0x83C90290 + 29;
uint8_t saved_stick_setting = 0;
bool resized = false;

void Resize(PPCContext& ctx, uint8_t* base, bool arcade) {
  if (resized == arcade) return;
  size_t i = 0;
  auto set = [&](uint32_t addr, float distance) {
    if (arcade) saved[i] = REX_LOAD_U32(addr);
    REX_STORE_U32(addr, arcade ? std::bit_cast<uint32_t>(distance) : saved[i]);
    ++i;
  };
  if (arcade) saved_stick_setting = REX_LOAD_U8(kDisableStickBoards);
  REX_STORE_U8(kDisableStickBoards, arcade ? 0 : saved_stick_setting);
  for (auto addr : kRinkLengths) {
    set(addr - 8, kWidth);
    set(addr, kLength);
  }
  for (auto addr : kEnds) set(addr, kLength / 2);
  for (auto addr : kGoals) set(addr, 27.1526f - kEndInset);
  // Rebuild the rectangles around the goal mouth, the net anchor (used
  // by 83510DB8) and goalie target from the new lines. These initializers
  // write only their own caches. The net's local vertices stay unchanged.
  PPCContext scratch = ctx;
  for (auto init : {sub_83833650, sub_83833678, sub_838336A0, sub_838336D0, sub_838336E8,
                    sub_83833700, sub_83833728, sub_838337C8, sub_838337E8, sub_83833818,
                    sub_8389FC60, sub_8389FC80, sub_838CC810})
    init(scratch, base);
  resized = arcade;
}
constexpr uint32_t kSettings = 0x83C1D218;  // match-local, installed by 828AE490, freed by 8289F930

// The style index (8331BA24) selects tuning tables. Play Now also copies
// individual settings when its style picker changes. Threes skips that
// picker, so apply the same preset to the live match, never to the profile.
// Compare Play Now at puck drop with all three styles on the same skill.
// Only overwrite fields that vary by preset. In particular, +60 tracks
// the style too, and Hardcore alters fields Simulation leaves unchanged.
constexpr uint32_t kGameSpeed = 76;  // 83403AE8
constexpr uint32_t kGameStyle = 348;
struct PresetField {
  uint32_t offset;  // bytes from the match settings pointer
  uint32_t value;
};
constexpr PresetField kHighImpact[] = {
    {60, 0}, {kGameSpeed, 5}, {80, 3}, {84, 0}, {88, 2}, {92, 2}, {96, 1},
    {104, 5}, {108, 6}, {112, 6}, {116, 6}, {120, 6},
    {132, 3}, {136, 6}, {140, 5}, {144, 5}, {148, 5}, {152, 6},
    {156, 5}, {160, 6}, {164, 5}, {168, 5}, {172, 2},
    {228, 0}, {240, 6}, {244, 6}, {248, 3}, {252, 0}, {256, 5}, {260, 6},
    {264, 1}, {268, 1}, {272, 2}, {276, 6}, {280, 6},
    {296, 5}, {300, 5}, {304, 6}, {312, 2}, {320, 4}, {324, 3},
    {332, 0}, {336, 0}, {340, 0}, {kGameStyle, 0}, {356, 1}, {360, 1}, {376, 6}, {380, 6},
};

// Offline skill comes from the picker (8331B890). Club skill comes from the session.
void ApplyMatchRules(uint8_t* base) {
  if (const uint32_t settings = REX_LOAD_U32(kSettings)) {
    if (nhl::threes::Active()) REX_STORE_U32(settings, nhl::threes::Difficulty());
    for (auto [offset, value] : kHighImpact) REX_STORE_U32(settings + offset, value);
    REX_STORE_U32(settings + 12, 0);   // 834877D8, offside
    REX_STORE_U32(settings + 16, 0);   // 834874C0, icing
    REX_STORE_U32(settings + 24, 0);   // 833C0888, injuries
    // 83413D28 checks a different auto-pull setting for each control mode.
    for (uint32_t offset : {360, 364, 368}) REX_STORE_U32(settings + offset, 0);
    REX_STORE_U32(settings + 372, 0);  // 83403948, broken stick frequency
  }
}

constexpr uint32_t kRules = 0x83C85EE0;
constexpr uint32_t kGame = 0x83C87508;
constexpr uint32_t kLastWhistle = 0x83C1D220 + 12;  // 83326280, 2 = goal
constexpr uint32_t kPuck = 0x83C1D274;
constexpr uint32_t kTeam = 48, kIndex = 57;
constexpr uint32_t kClubs = 0x83C1D26C;
constexpr uint32_t kDraw = kGame + 12;
// +436 counts all periods. +432 stops at OT and also encodes shot attempts.
nhl::arcade::RestartCheckpoint restart;
struct Milestone {
  uint32_t tick;
  nhl::arcade::RestartCheckpoint state;
};
std::optional<Milestone> milestone;
bool PeriodOpener(uint8_t* base) {
  return REX_LOAD_U32(kGame + 436) != restart.lastDrawPeriod;
}

bool Attempt(uint8_t* base) {
  const uint32_t phase = REX_LOAD_U32(kGame + 432);
  return phase == 238 || phase == 255 || REX_LOAD_U8(kGame + 440);  // 83403848
}

uint32_t Slot(uint8_t* base, int team, int slot) {
  return REX_LOAD_U32(kGame + 216 + 4 * (6 * team + slot));
}

// The same animation jobs also run for goalies and the bench.
bool ActiveSkater(uint8_t* base, uint32_t player) {
  if (!player) return false;
  const unsigned team = REX_LOAD_U8(player + kTeam);
  if (team > 1) return false;
  for (int slot = 1; slot <= 5; ++slot)
    if (player == Slot(base, team, slot)) return true;
  return false;
}

// The same position slots as overtime.cpp. The club may skate either handedness.
uint32_t Skater(uint8_t* base, int team, bool defence_first) {
  constexpr int defence[] = {1, 2, 4, 3, 5};  // LD, RD, C, LW, RW
  constexpr int forward[] = {4, 3, 5, 1, 2};
  for (int slot : (defence_first ? defence : forward)) {
    const uint32_t player = Slot(base, team, slot);
    if (player && REX_LOAD_U8(player + kTeam) == team && REX_LOAD_U8(player + kIndex) < 40) return player;
  }
  return 0;
}

// Penalty names in the guest table at 839C9A20. Obstruction variants have
// their own entries and are outside this format's four calls.
bool Allowed(int type) {
  return type == 7 || type == 17 || type == 24 || type == 26;  // delay, hook, slash, trip
}
}  // namespace

// The team line-change query also controls the fatigue model. 83386B98
// passes the fixed-line flag to both energy drain (8350BD80) and recovery
// (8350B960), including the native no-line-change multiplier while resting.
extern "C" REX_FUNC(sub_83514D50) {
  if (nhl::online::ArcadeThrees()) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_83514D50(ctx, base);
}

// Match the native fixed-line path in 833A91C0. Suppress the change
// decision itself, before the outgoing skater starts toward the bench.
extern "C" REX_FUNC(sub_83409958) {
  if (!nhl::online::ArcadeThrees()) __imp__sub_83409958(ctx, base);
}

namespace {
float ReadFloat(uint8_t* base, uint32_t addr) {
  return std::bit_cast<float>(REX_LOAD_U32(addr));
}

void WriteFloat(uint8_t* base, uint32_t addr, float value) {
  REX_STORE_U32(addr, std::bit_cast<uint32_t>(value));
}

// SetVelocity also recomputes horizontal speed and heading.
void RefreshVelocity(PPCContext& ctx, uint8_t* base, uint32_t body) {
  PPCContext scratch = ctx;
  scratch.r3.u64 = body;
  scratch.r4.u64 = body + nhl::trajectory::kVelocity;
  sub_8358CAC8(scratch, base);
}

// The draw holds the formation before the skating jobs run. Discard
// motion accumulated by those jobs too. 833B7730 stamps the release tick
// in draw+40. Ramp to skating speed over the first strides after release.
void LimitStride(PPCContext& ctx, uint8_t* base, uint32_t body, float maximum) {
  const float vx = ReadFloat(base, body + 80), vz = ReadFloat(base, body + 88);
  const float speed2 = vx * vx + vz * vz;
  if (speed2 > maximum * maximum) {
    const float ratio = maximum / std::sqrt(speed2);
    WriteFloat(base, body + 80, vx * ratio);
    WriteFloat(base, body + 88, vz * ratio);
    RefreshVelocity(ctx, base, body);
  }
  const float x = ReadFloat(base, body + 64), z = ReadFloat(base, body + 72);
  const float dx = ReadFloat(base, body + 48) - x, dz = ReadFloat(base, body + 56) - z;
  const float step2 = dx * dx + dz * dz;
  if (step2 > maximum * maximum) {
    const float ratio = maximum / std::sqrt(step2);
    WriteFloat(base, body + 48, x + dx * ratio);
    WriteFloat(base, body + 56, z + dz * ratio);
  }
}

// Keep an extra three inches beyond the normal nine-inch skating clearance.
// These insets apply to skaters only, never to the shared rink planes.
constexpr float kHipRadius = .3048f;
constexpr float kShoulderRadius = .127f;

// Read the same live corner centres and side plane as the guest rink.
// The straight sections and rounded corners share one distance test.
struct Boards {
  explicit Boards(uint8_t* base)
      : side(ReadFloat(base, 0x83C84988)), end(ReadFloat(base, 0x83C8497C)),
        radius(ReadFloat(base, 0x83C8495C) - side) {}

  bool Clip(float x, float z, float& tx, float& tz, float inset = 0) const {
    const float dx = x - std::clamp(x, -side, side);
    const float dz = z - std::clamp(z, -end, end);
    const float d2 = dx * dx + dz * dz;
    const float limit = radius - inset;
    if (d2 <= limit * limit) return false;
    const float scale = limit / std::sqrt(d2) - 1.f;
    tx += dx * scale;
    tz += dz * scale;
    return true;
  }

  float side, end, radius;
};

// The whistle stops the clock before the hit finishes. Both GAME_ON
// and GOOF_OFF still publish the on-ice skaters' animation roots.
bool SkatersOnIce(PlayState state) {
  return state.sitcom == 4 || state.sitcom == 5;
}

}  // namespace

// A hit can publish world-space animation without a board test. Reject
// positions beyond the glass and impossible steps out of a pin. The
// normal contact pass owns skating velocity, body radii and pair contact.
extern "C" REX_FUNC(sub_8358C8C8) {
  const uint32_t body = ctx.r3.u32;
  __imp__sub_8358C8C8(ctx, base);
  if (!resized) return;
  const bool animation = ctx.lr == 0x83357F64;
  if (!animation && ctx.lr != 0x8342CAEC) return;
  const Boards boards(base);
  float x = ReadFloat(base, body + 48), z = ReadFloat(base, body + 56);
  const float px = ReadFloat(base, body + 64), pz = ReadFloat(base, body + 72);
  const float dx = x - px, dz = z - pz;
  bool recovery = false;
  // A pin can move the root almost a metre per tick as the stored
  // velocity decays. Use the guest stride only when leaving the wall
  // faster than 13.5 m/s and the displacement disagrees with velocity.
  // The 1.5 m band is only a direction test. An incoming hit must
  // never inherit its offset when we project the new position.
  float inwardX = 0, inwardZ = 0;
  if (dx * dx + dz * dz > .45f * .45f && boards.Clip(px, pz, inwardX, inwardZ, 1.5f) &&
      dx * inwardX + dz * inwardZ > 0) {
    const float vx = ReadFloat(base, body + 80), vz = ReadFloat(base, body + 88);
    const float ex = dx - vx, ez = dz - vz;
    if (ex * ex + ez * ez > .25f * .25f && vx * vx + vz * vz < .45f * .45f) {
      x = px + vx;
      z = pz + vz;
      recovery = true;
    }
  }
  float tx = 0, tz = 0;
  if (!boards.Clip(x, z, tx, tz, kHipRadius) && !recovery) return;
  if (!SkatersOnIce(ReadPlayState(base)) || Attempt(base) ||
      REX_LOAD_U32(body) != nhl::trajectory::kSkelVtable) return;
  const uint32_t player = REX_LOAD_U32(body + 0xC0);
  if (!ActiveSkater(base, player)) return;
  const uint32_t root = (animation ? ctx.r30.u32 : ctx.r31.u32) + 32;
  for (const uint32_t at : {body + 48, root}) {
    WriteFloat(base, at, x + tx);
    WriteFloat(base, at + 8, z + tz);
  }
}

namespace {
// A pin can queue both world-space poses before the collision job runs.
// Measure on the interpolated frame. Snapping even one axis to a simulation
// sample makes the skater stutter as the camera follows the boards.
struct BoardPose {
  uint32_t id, record, pose, player;
  float x, z, tx = 0, tz = 0;

  void Fit(uint8_t* base, const Boards& boards) {
    // Use the upper arm pivots at the pads. The clavicle origins (80/111)
    // sit near the neck and can remain inside while a shoulder crosses.
    boards.Clip(x + tx, z + tz, tx, tz, kHipRadius);
    for (unsigned joint : {81u, 112u}) {
      const uint32_t at = pose + 64 * joint + 48;
      boards.Clip(ReadFloat(base, at) + tx, ReadFloat(base, at + 8) + tz, tx, tz, kShoulderRadius);
    }
  }

  // Hit reaction 67 can keep playing a rejected launch for several
  // frames. Bound only this pose to the swept skater underneath it.
  // Allow the interpolator the whole stride plus a foot of body lean.
  void LimitHitDrift(uint8_t* base, const Boards& boards) {
    const auto anim = REX_LOAD_U32(player + 80);
    const auto current = anim ? REX_LOAD_U32(anim + 76) : 0;
    const auto action = current ? REX_LOAD_U32(current + 4) : 0;
    if (!action || REX_LOAD_U32(action) != 67) return;
    const auto body = REX_LOAD_U32(player + 32);
    if (!body) return;
    const float bx = ReadFloat(base, body + 48), bz = ReadFloat(base, body + 56);
    float nx = 0, nz = 0;
    if (!boards.Clip(bx, bz, nx, nz, 1.5f)) return;
    const float sx = ReadFloat(base, body + 64) - bx, sz = ReadFloat(base, body + 72) - bz;
    const float stride2 = sx * sx + sz * sz;
    const float hx = x + tx - bx, hz = z + tz - bz;
    const float t = stride2 > 0 ? std::clamp((hx * sx + hz * sz) / stride2, 0.f, 1.f) : 0.f;
    const float dx = hx - t * sx, dz = hz - t * sz;
    constexpr float lean = .3048f;
    const float d2 = dx * dx + dz * dz;
    if (d2 <= lean * lean) return;
    const float scale = lean / std::sqrt(d2) - 1.f;
    tx += dx * scale;
    tz += dz * scale;
    Fit(base, boards);
  }

  void PreservePin(const BoardPose& pinned) {
    // Independent projections can flatten a pin into one body. Use
    // the original hip order to keep the checker on the ice side.
    if (pinned.tx == 0 && pinned.tz == 0) return;
    const float depth = std::hypot(pinned.tx, pinned.tz);
    const float nx = pinned.tx / depth, nz = pinned.tz / depth;
    const float lost = depth - (tx * nx + tz * nz);
    if (lost <= 0) return;
    const float dx = x - pinned.x, dz = z - pinned.z;
    const float along = std::abs(dx * nz - dz * nx);
    const float across = dx * nx + dz * nz;
    if (across <= 0 || along >= .75f) return;
    // A hit may already overlap before clipping. Taper clearance as
    // the players pass and fade it out as contact ends or the two hips
    // draw level, so swapping front and back cannot flip the pair.
    const float clearance = .48f - .64f * along;
    const float push = std::clamp(clearance - (across - lost), 0.f, std::min(lost, 3.f * across));
    tx += nx * push;
    tz += nz * push;
  }
};
}  // namespace

extern "C" REX_FUNC(sub_83619A68) {
  if (!resized || Attempt(base)) return __imp__sub_83619A68(ctx, base);
  const auto state = ReadPlayState(base);
  // Replay and the transition to the next draw can still submit the
  // outgoing hit. Fit those poses without changing simulation history.
  const bool playback = restart.lastDrawPeriod != ~0u &&
                        (state.sitcom == 10 || state.sitcom == 2 || state.sitcom == 3);
  if (!SkatersOnIce(state) && !playback) return __imp__sub_83619A68(ctx, base);
  const uint32_t service = REX_LOAD_U32(0x83B6DDE8);
  if (!service) return __imp__sub_83619A68(ctx, base);

  const Boards boards(base);
  constexpr unsigned bones = 174, bytes = bones * 64;
  static uint32_t scratch = 0;
  static std::array<unsigned, 40> standing{};
  static uint32_t stamp = 0;
  const uint32_t start = REX_LOAD_U32(kDraw + 36);
  const uint32_t tick = REX_LOAD_U32(kGame + 168);
  // The first two playback ticks may still show the previous whistle.
  // Apply board clearance to those frames before capturing the lineup.
  const bool hold = nhl::arcade::HoldingFormation(base) && tick - start >= 2;
  const uint32_t liveTicks = tick - REX_LOAD_U32(kDraw + 40);
  // Release replaces the draw timestamp. Keep the planted pose across
  // that transition only, never into a new formation or period opener.
  if (hold ? stamp != start : !state.live() || liveTicks >= 6 || restart.lastTeam < 0) standing.fill(0);
  stamp = start;

  std::array<BoardPose, 10> skaters{};
  unsigned count = 0;
  bool contact = false;
  for (unsigned team = 0; team < 2; ++team) {
    for (int slot = 1; slot <= 5; ++slot) {
      const uint32_t player = Slot(base, team, slot);
      if (!player) continue;
      const unsigned id = REX_LOAD_U8(player + kIndex);
      if (id >= standing.size()) continue;
      const uint32_t record = service + 10256 + 144 * id;
      if (REX_LOAD_U32(record + 12) != 2) continue;
      const uint32_t pose = REX_LOAD_U32(record + 128);
      if (!pose) continue;
      const uint32_t hips = pose + 64 * 2 + 48;
      auto& skater = skaters[count++];
      skater = {id, record, pose, player, ReadFloat(base, hips), ReadFloat(base, hips + 8)};
      if (!hold && !standing[id]) {
        skater.Fit(base, boards);
        contact |= skater.tx != 0 || skater.tz != 0;
      }
    }
  }
  for (unsigned i = 0; i < count; ++i) {
    // A correction to one checker must not become another pin.
    auto skater = skaters[i];
    if (!hold) {
      if (contact) {
        for (unsigned j = 0; j < count; ++j)
          if (i != j) skater.PreservePin(skaters[j]);
      }
      // A visual recovery must never push the other skater.
      if (!standing[skater.id]) {
        // Playback poses can be from a different tick than the body.
        if (SkatersOnIce(state)) skater.LimitHitDrift(base, boards);
        if (skater.tx == 0 && skater.tz == 0) continue;
      }
    }
    // Skinning retains the submitted pointer. Keep one persistent buffer
    // per skater and reuse the initial planted pose during the reset.
    if (!scratch) scratch = nhl::guest::GuestAlloc(bytes * standing.size());
    if (!scratch) continue;
    const uint32_t copy = scratch + bytes * skater.id;
    auto& remaining = standing[skater.id];
    if (!remaining) std::memcpy(base + copy, base + skater.pose, bytes);
    if (hold) {
      remaining = 8;
    } else if (remaining) {
      // Ease out of the standing pose over the first few playback frames.
      // The underlying strides keep advancing while the clock is stopped.
      const float weight = 1.f / std::min(remaining, 6u - liveTicks);
      --remaining;
      for (unsigned offset = 64; offset < bytes; offset += 4) {
        if (offset % 16 == 12) continue;  // preserve homogeneous components
        const float from = ReadFloat(base, copy + offset);
        const float to = ReadFloat(base, skater.pose + offset);
        WriteFloat(base, copy + offset, std::lerp(from, to, weight));
      }
    } else {
      for (unsigned joint = 1; joint < bones; ++joint) {
        const uint32_t at = copy + 64 * joint + 48;
        WriteFloat(base, at, ReadFloat(base, at) + skater.tx);
        WriteFloat(base, at + 8, ReadFloat(base, at + 8) + skater.tz);
      }
    }
    REX_STORE_U32(skater.record + 128, copy);
  }
  __imp__sub_83619A68(ctx, base);
  for (unsigned i = 0; i < count; ++i)
    REX_STORE_U32(skaters[i].record + 128, skaters[i].pose);
}

namespace nhl::arcade {
// A rewind has a new stream index and ordinal, but restores the same take
// tick. Reuse the pre-draw decision, even if the first try already released
// the puck and cleared goalRestart. A new match can reuse tick zero.
RestartCheckpoint SaveRestart(uint32_t takeTick) {
  if (!milestone || milestone->tick != takeTick) milestone = Milestone{takeTick, restart};
  else restart = milestone->state;
  return restart;
}

void RestoreRestart(uint32_t takeTick, const RestartCheckpoint& saved) {
  milestone = Milestone{takeTick, saved};
  restart = saved;
}

bool HoldingFormation(uint8_t* base) {
  return resized && ReadPlayState(base).sitcom == 3 && REX_LOAD_U32(kDraw + 60) == 2 &&
         !PeriodOpener(base) && !Attempt(base);
}

void LimitRestartMotion(PPCContext& ctx, uint8_t* base) {
  if (!resized || Attempt(base)) return;
  const auto state = ReadPlayState(base);
  const bool hold = HoldingFormation(base);
  const uint32_t age = REX_LOAD_U32(kGame + 168) - REX_LOAD_U32(kDraw + 40);
  // The contested drop clears restart.lastTeam. Only possession restarts use
  // the acceleration limit, in metres per tick at 30 simulation Hz.
  if (!hold && (!state.live() || age >= 30 || restart.lastTeam < 0)) return;
  for (int team = 0; team < 2; ++team) {
    const uint32_t club = REX_LOAD_U32(kClubs + 4 * team);
    for (int slot = 1; club && slot < 7; ++slot) {
      const uint32_t player = REX_LOAD_U32(club + 424 + 4 * slot);
      const uint32_t body = player ? REX_LOAD_U32(player + 32) : 0;
      if (!body || REX_LOAD_U32(body) != nhl::trajectory::kSkelVtable) continue;
      LimitStride(ctx, base, body, hold ? 0.f : 0.014f * age);
    }
  }
}

void Goal(uint8_t* base, uint32_t scorer) {
  const int team = REX_LOAD_U8(scorer + kTeam);
  if (team < 2) restart.goalRestart = 1 - team;
}

// Both ordinary calls (83485BD0) and the game's breakaway path (83481520)
// arrive with r4 offender, r5 victim, r6 penalty flags, r7 infraction.
// Use the native delayed-shot path. It handles advantage, the whistle, shooter
// control and the one-on-one play without adding a penalty to the box.
void Penalty(PPCContext& ctx, uint8_t* base) {
  const uint32_t offender = ctx.r4.u32;
  if (!offender || !Allowed(ctx.r7.s32) || REX_LOAD_U8(kRules + 68)) return;
  const int team = REX_LOAD_U8(offender + kTeam);
  if (team > 1 || Attempt(base)) return;
  // Delay of game has no victim. Use the opposing centre, then another skater.
  uint32_t shooter = ctx.r5.u32;
  if (!shooter || REX_LOAD_U8(shooter + kTeam) != 1 - team || REX_LOAD_U32(shooter + 40) != 0)
    shooter = Skater(base, 1 - team, false);
  if (!shooter) return;
  ctx.r5.u64 = shooter;
  ctx.r6.u64 = 0x80;  // shot only, as tested by 83487CC0
  REXLOG_INFO("[arcade] penalty {} on team {}, shot for player {}", ctx.r7.s32, team, unsigned(REX_LOAD_U8(shooter + kIndex)));
  __imp__sub_83481520(ctx, base);
  // 83488C00 normally ends a breakaway after one second outside the
  // scoring area. Keep advantage until a touch (83487140) or whistle.
  REX_STORE_U32(kRules + 72, 0x7FFFFFFF);
}
}  // namespace nhl::arcade

extern "C" REX_FUNC(sub_83481520) {
  if (nhl::online::ArcadeThrees()) return nhl::arcade::Penalty(ctx, base);
  __imp__sub_83481520(ctx, base);
}

// Faceoff rules reset. Use the game's Off settings for both AI and officials,
// including its hybrid icing path. This is the match's copy, not the profile.
extern "C" REX_FUNC(sub_83486FD0) {
  if (nhl::online::ArcadeThrees()) {
    if (!Attempt(base)) {
      // Centre indices into the horizontal and longitudinal spot tables.
      REX_STORE_U32(kDraw + 52, 1);
      REX_STORE_U32(kDraw + 56, 2);
    }
    nhl::arcade::ResetPuck();
    ApplyMatchRules(base);
  }
  __imp__sub_83486FD0(ctx, base);
}

// Preserve the last possession across the whistle. A goal takes precedence.
// On a cover the attacking side gets the puck back at centre.
extern "C" REX_FUNC(sub_83481038) {
  if (nhl::online::ArcadeThrees()) {
    if (const uint32_t puck = REX_LOAD_U32(kPuck)) {
      const uint32_t owner = REX_LOAD_U32(puck + 180);
      if (owner < 40) restart.lastTeam = owner / 20;
    }
    // Any whistle ends advantage. 83485F90 emits its own reason 4
    // whistle. Let that single call through without awarding twice.
    if (ctx.r4.u32 != 4 && REX_LOAD_U8(kRules + 68) && !Attempt(base)) {
      const uint32_t offender = REX_LOAD_U32(kRules + 80), shooter = REX_LOAD_U32(kRules + 84);
      const int type = REX_LOAD_U8(kRules + 67);
      if (offender && shooter && Allowed(type)) {
        REXLOG_INFO("[arcade] whistle {} ends advantage for penalty {}", ctx.r4.u32, type);
        ctx.r4.u64 = offender;
        ctx.r5.u64 = shooter;
        ctx.r6.u64 = type;
        return sub_83485F90(ctx, base);
      }
    }
  }
  __imp__sub_83481038(ctx, base);
}

// Phase 1 uses the same placement routine for each on-ice player. Supply
// the formation before the guest commits trajectories and animation poses.
extern "C" REX_FUNC(sub_833CFBE0) {
  const uint32_t draw = ctx.r3.u32, player = ctx.r4.u32, pos = ctx.r5.u32;
  __imp__sub_833CFBE0(ctx, base);
  if (!nhl::online::ArcadeThrees() || draw != kDraw || Attempt(base)) return;
  const int team = REX_LOAD_U8(player + kTeam);
  if (team > 1) return;
  const uint32_t club = REX_LOAD_U32(kClubs + 4 * team);
  if (!club) return;
  const float attack = std::bit_cast<float>(REX_LOAD_U32(club + 196));
  if (std::abs(attack) != 1.f) return;
  if (player == Slot(base, team, 0)) {
    // Centre draws use a fixed formation, even when the goal planes move.
    // Start in front of the new net on the opener and after every whistle.
    REX_STORE_U32(pos, 0);
    REX_STORE_U32(pos + 8, std::bit_cast<uint32_t>(-attack * (25.2349f - kEndInset)));
    return;
  }
  if (PeriodOpener(base)) return;
  const bool defence = player == Slot(base, team, 1) || player == Slot(base, team, 2);
  const bool centre = player == Slot(base, team, 4);
  const bool wing = player == Slot(base, team, 3);
  if (!defence && !centre && !wing && player != Slot(base, team, 5)) return;
  const bool left = wing || (centre && !Slot(base, team, 3));
  const float side = defence ? 0.f : (left ? -1.f : 1.f) * attack * (kWidth / 2 - 1.5f);
  REX_STORE_U32(pos, std::bit_cast<uint32_t>(side));
  REX_STORE_U32(pos + 8, std::bit_cast<uint32_t>(-attack * (defence ? 6.f : 1.5f)));
}

// Use the game's skip request only from the broadcast readiness check.
// Leave the goal story to normal replay playback and controller skips.
REX_EXTERN(__imp__sub_8330C9B0);
extern "C" REX_FUNC(sub_8330C9B0) {
  if (ctx.lr == 0x834D536C && nhl::online::ArcadeThrees()) {
    const auto state = REX_LOAD_U32(0x83C1D220);
    if (state == 1 || (state == 10 && REX_LOAD_U32(kLastWhistle) != 2)) {
      ctx.r3.u64 = 1;
      return;
    }
  }
  __imp__sub_8330C9B0(ctx, base);
}

// The manual and delayed-penalty paths can still request an extra attacker.
// This is a toggle. Use the same goalie lookup as the guest so a request to
// restore an empty net can still go through.
extern "C" REX_FUNC(sub_833DCFD8) {
  if (nhl::online::ArcadeThrees() && ctx.r3.u32 < 2) {
    PPCContext check = ctx;
    check.r3.u64 = REX_LOAD_U32(kClubs + 4 * ctx.r3.u32);
    if (check.r3.u32) {
      sub_83384930(check, base);
      if (check.r3.u32) {
        if (std::getenv("NHL_3V3_TRACE"))
          REXLOG_INFO("[arcade] kept goalie {} for team {}", unsigned(REX_LOAD_U8(check.r3.u32 + kIndex)),
                      ctx.r3.u32);
        return;
      }
    }
  }
  __imp__sub_833DCFD8(ctx, base);
}

// The post-goal coach can swap the starter and backup on a large deficit.
extern "C" REX_FUNC(sub_8338F6B0) {
  if (!nhl::online::ArcadeThrees()) return __imp__sub_8338F6B0(ctx, base);
  ctx.r3.u64 = 0;  // No substitution.
}

// Skip injury evaluation even when a hit overrides the match setting.
extern "C" REX_FUNC(sub_833C0888) {
  if (!nhl::online::ArcadeThrees()) return __imp__sub_833C0888(ctx, base);
  ctx.r3.u64 = 1;  // Player exempt from injury.
}

// Some stick losses bypass the frequency roll. Reject them before the
// stick detaches or the AI begins a replacement trip to the bench.
extern "C" REX_FUNC(sub_83410268) {
  if (!nhl::online::ArcadeThrees()) return __imp__sub_83410268(ctx, base);
  ctx.r3.s64 = -1;  // No break location or drop.
}

extern "C" REX_FUNC(sub_834106F8) {
  if (!nhl::online::ArcadeThrees()) return __imp__sub_834106F8(ctx, base);
  ctx.r3.u64 = 0;  // Alternate path returns a boolean.
}

// One referee drop and centre contest at the start of each period.
extern "C" REX_FUNC(sub_833DBA28) {
  if (nhl::online::ArcadeThrees() && !Attempt(base)) {
    restart.lastDrawPeriod = REX_LOAD_U32(kGame + 436);
    restart.goalRestart = restart.lastTeam = -1;
    if (const uint32_t st = REX_LOAD_U32(kSettings))
      REXLOG_INFO("[arcade] style {} skill {} speed {}", REX_LOAD_U32(st + kGameStyle), REX_LOAD_U32(st),
                  REX_LOAD_U32(st + kGameSpeed));
    REXLOG_INFO("[arcade] opening faceoff for period {}", restart.lastDrawPeriod);
  }
  __imp__sub_833DBA28(ctx, base);
}

// Maintain the formation and clear any new skating input until release.
static void PlaceFormation(PPCContext& ctx, uint8_t* base, uint32_t draw) {
  for (int side = 0; side < 2; ++side) {
    for (int slot = 0; slot <= 5; ++slot) {
      if (const uint32_t skater = Slot(base, side, slot)) {
        if (slot) {
          REX_STORE_U32(skater + 144, 0);
          ctx.r3.u64 = skater;
          sub_835CD258(ctx, base);
        }
        // 8358C840 resets the vectors, but 8358C9A0 immediately rebuilds
        // them from cached speed when 833CFFF8 sets the new heading.
        const uint32_t body = REX_LOAD_U32(skater + 32);
        if (body) REX_STORE_U32(body + 144, 0);
        ctx.r3.u64 = draw;
        ctx.r4.u64 = skater;
        sub_833CFFF8(ctx, base);
      }
    }
  }
}

// The normal draw gives a free controller to the centre. On a free
// restart both teams start from defence. Leave position locks, goalies,
// other local players and EASHL's assigned pros with their controllers.
static void SelectDefender(const PPCContext& ctx, uint8_t* base, int team) {
  if (!nhl::threes::Active()) return;
  uint32_t defender = Slot(base, team, 1);
  if (!defender) defender = Slot(base, team, 2);
  if (!defender || REX_LOAD_U8(defender + kTeam) != team ||
      REX_LOAD_U8(defender + 0x22C) != 0xFF) return;
  for (int slot : {4, 3, 5}) {
    const uint32_t forward = Slot(base, team, slot);
    if (!forward || REX_LOAD_U8(forward + kTeam) != team) continue;
    const unsigned id = REX_LOAD_U8(forward + 0x22C);
    if (id >= 12) continue;
    const uint32_t controller = 0x83C86230 + 160 * id;
    if (REX_LOAD_U8(controller + 1) != id ||
        REX_LOAD_U8(controller + 2) != REX_LOAD_U8(forward + kIndex) ||
        REX_LOAD_U8(controller + 3) != 0xFF) continue;
    PPCContext attach = ctx;
    attach.r3.u64 = controller;
    attach.r4.u64 = defender;
    sub_83521318(attach, base);
    return;
  }
}

// Run from the existing 833DEAE0 hook, before the guest can hand the puck
// to the official (8330C108), queue his drop, or lock the centres together.
// Preserve the phase-1 checkpoint used by the relay and spectator restore.
bool nhl::arcade::Restart(PPCContext& ctx, uint8_t* base) {
  if (!nhl::online::ArcadeThrees() || Attempt(base) || PeriodOpener(base)) return false;
  const uint32_t draw = ctx.r3.u32;
  if (draw != kDraw) return false;
  const uint32_t phase = REX_LOAD_U32(draw + 60);
  if (phase == 0) {
    REX_STORE_U32(draw + 60, 1);
    sub_82DC7488(ctx, base);
    REX_STORE_U32(draw + 36, ctx.r3.u32);
    sub_833FCF40(ctx, base);
    sub_833FCF80(ctx, base);
    return true;
  }
  const uint32_t puck = REX_LOAD_U32(kPuck);
  if (!puck) return false;
  const int other = restart.lastTeam < 0 ? 0 : 1 - restart.lastTeam;
  const int team = restart.goalRestart >= 0 && REX_LOAD_U32(kLastWhistle) == 2 ? restart.goalRestart : other;
  const uint32_t player = Skater(base, team, true);
  if (!player) return false;
  const unsigned index = REX_LOAD_U8(player + kIndex);
  // The follow camera reads the carrier during the hold. Give the defender
  // control before its first frame and repair a lost binding before release.
  auto ensurePossession = [&] {
    if (REX_LOAD_U32(puck + 180) != index || REX_LOAD_U32(kRules) != player) {
      ctx.r3.u64 = player;
      sub_83312A48(ctx, base);
    }
  };
  if (phase == 2) {
    // One second in the gameplay view before release. Phase two and
    // the draw timestamp travel in the guest checkpoint with the lineup.
    // 8335EF88 drains a skipped draw synchronously without advancing time.
    const bool drain = uint32_t(ctx.lr) == 0x8335EFAC;
    PlaceFormation(ctx, base, draw);
    ensurePossession();
    if (!drain && REX_LOAD_U32(kGame + 168) - REX_LOAD_U32(draw + 36) < 30) return true;
    restart.goalRestart = -1;
    restart.lastTeam = team;
    ctx.r3.u64 = draw;
    sub_833CDC10(ctx, base);
    ensurePossession();
    REXLOG_INFO("[arcade] restart team {} player {} owner {}", team, unsigned(REX_LOAD_U8(player + kIndex)),
                REX_LOAD_U32(puck + 180));
    return true;
  }
  // Reset the rules and line state even when presentation skipped to
  // a later phase. The normal setup also sends a centre matchup event
  // and moves the referee to the dot. Neither belongs on a free start.
  REX_STORE_U32(draw + 40, uint32_t(-1));
  REX_STORE_U32(draw + 44, uint32_t(-1));
  REX_STORE_U32(draw + 48, uint32_t(-1));
  sub_834096A0(ctx, base);
  sub_835841D0(ctx, base);
  sub_83486FD0(ctx, base);
  ctx.r3.u64 = 1;
  sub_83528DC8(ctx, base);
  const uint32_t world = REX_LOAD_U32(0x83C1E89C);
  const uint32_t official = world ? REX_LOAD_U32(world + 164) : 0;
  if (official) {
    ctx.r3.u64 = official;
    ctx.f1.f64 = kWidth / 2 - 1.f;
    ctx.f2.f64 = 7.f;
    sub_833B7428(ctx, base);
  }
  PlaceFormation(ctx, base, draw);
  for (int side = 0; side < 2; ++side) {
    ctx.r3.u64 = REX_LOAD_U32(kClubs + side * 4);
    sub_8339DE28(ctx, base);
    SelectDefender(ctx, base, side);
  }
  // Release the previous carrier before placing the puck, while the clock is stopped.
  ctx.r3.u64 = 0;
  sub_8337DC88(ctx, base);
  // Set current and previous position and clear velocity before pickup.
  // An ownership change alone leaves the physical puck at centre.
  const uint32_t body = REX_LOAD_U32(player + 32);
  const float z = std::bit_cast<float>(REX_LOAD_U32(body + 56));
  ctx.r3.u64 = puck;
  ctx.f1.f64 = std::bit_cast<float>(REX_LOAD_U32(body + 48));
  ctx.f2.f64 = z - std::copysign(0.75f, z);
  sub_833B7428(ctx, base);
  REX_STORE_U8(puck + 240, 0);
  REX_STORE_U32(puck + 44, 0);
  ensurePossession();
  REX_STORE_U32(draw + 60, 2);
  REX_STORE_U32(draw + 36, REX_LOAD_U32(kGame + 168));
  REXLOG_INFO("[arcade] formation ready for team {} player {} owner {}", team, index, REX_LOAD_U32(puck + 180));
  return true;
}

// Restore even if the online session was cleared before the match destructor.
extern "C" REX_FUNC(sub_8289F930) {
  const bool match = REX_LOAD_U32(ctx.r3.u32 + 64) != 0;
  __imp__sub_8289F930(ctx, base);
  if (match) {
    nhl::arcade::EndScore();
    Resize(ctx, base, false);
  }
}

// A rematch keeps the arena and confirmed lineup. Its score, puck queue
// and first contested draw must start fresh even if both games end in period 0.
void nhl::arcade::BeginMatch(uint8_t* base) {
  restart = {};
  milestone.reset();
  StartScore();
  ApplyMatchRules(base);
}

// The rink builder derives board planes, rounded corners and AI limits from
// the selected preset. The international override is only needed during construction.
extern "C" REX_FUNC(sub_83405FD0) {
  Resize(ctx, base, nhl::online::ArcadeThrees());
  if (!resized) return __imp__sub_83405FD0(ctx, base);
  nhl::arcade::BeginMatch(base);
  constexpr uint32_t international = 0x83AC8AA0;
  const uint32_t wide = REX_LOAD_U32(international);
  REX_STORE_U32(international, std::bit_cast<uint32_t>(kWidth));
  __imp__sub_83405FD0(ctx, base);
  REX_STORE_U32(international, wide);
  REXLOG_INFO("[arcade] rink width {} m length {} m goal line {} m", std::bit_cast<float>(REX_LOAD_U32(0x83AC8A28)),
              2 * std::bit_cast<float>(REX_LOAD_U32(0x83C84984)), std::bit_cast<float>(REX_LOAD_U32(0x83C97D40)));
}

// The follow camera clamps its target before smoothing it and computing
// the eye and angles. Presets have independent, sometimes reversed, limits
// in feet. Keep their original distance from each end wall. The caller's
// output is in metres and the camera handles mirroring for the next period.
REX_EXTERN(__imp__sub_8343B6D0);
extern "C" REX_FUNC(sub_8343B6D0) {
  const uint32_t preset = ctx.r4.u32;
  __imp__sub_8343B6D0(ctx, base);
  if (!nhl::online::ArcadeThrees()) return;
  const auto read = [&](uint32_t p) { return std::bit_cast<float>(REX_LOAD_U32(p)); };
  const float a = read(preset + 24) * 0.3048f, b = read(preset + 28) * 0.3048f;
  const float lower = std::min(a, b) + kEndInset, upper = std::max(a, b) - kEndInset;
  if (!(lower < 0.f && upper > 0.f)) return;
  const uint32_t z = ctx.r3.u32 + 8;
  const float original = read(z);
  const float target = std::clamp(original, lower, upper);
  REX_STORE_U32(z, std::bit_cast<uint32_t>(target));
  static const bool trace = [] {
    const char* value = std::getenv("NHL_CAM_PROBE");
    return value && *value && *value != '0';
  }();
  if (trace) {
    static thread_local int last = -2;
    const int edge = original < lower ? -1 : original > upper ? 1 : 0;
    if (edge != last)
      REXLOG_INFO("[cam-probe] Threes limits {:.2f}..{:.2f}, target {:.2f} -> {:.2f}",
                  lower, upper, original, target);
    last = edge;
  }
}

// 83591970 places the bench and 835A3020 updates it during play. Both
// ask for the same seat vector as the animation system (8332F850).
// Move the row with the side boards, preserving the pose and goalie offsets.
extern "C" REX_FUNC(sub_83582C90) {
  const uint32_t seat = ctx.r6.u32;
  __imp__sub_83582C90(ctx, base);
  if (seat >= 14 || !nhl::online::ArcadeThrees()) return;
  const uint32_t pos = ctx.r3.u32;
  const float x = std::bit_cast<float>(REX_LOAD_U32(pos));
  REX_STORE_U32(pos, std::bit_cast<uint32_t>(x - kSideInset));
}

bool nhl::arcade::UsePlayerBoards() {
  return nhl::online::ArcadeThrees() || nhl::threes::Selecting();
}

// The ANT player collision world (body 47 at 83351478) uses authored
// boxes in anim.cba, independent of both the puck planes and the arena.
// GD chunks and floats are little-endian. Box half extents and transform
// translations are in centimetres, with X across the rink and Z along it.
bool nhl::arcade::ResizePlayerBoards(std::vector<uint8_t>& bytes) {
  auto word = [&](size_t offset) {
    uint32_t value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
  };
  auto tag = [&](size_t offset, const char* name) {
    return std::memcmp(bytes.data() + offset, name, 8) == 0;
  };
  if (bytes.size() < 32 || !tag(0, "GD.STRMl") || word(8) != bytes.size() ||
      !tag(16, "GD.REFLl") || word(24) < 16 || word(24) > bytes.size() - 16) return false;

  constexpr float side = kSideInset * 100, end = kEndInset * 100;
  constexpr uint32_t box = 0x9f64ded9;  // BoxVolumeProperty
  constexpr uint32_t part = 0x62e41cca;  // PartProperty
  unsigned changed = 0, parts = 0;
  for (size_t p = 16 + word(24); p < bytes.size();) {
    if (bytes.size() - p < 16 || !tag(p, "GD.DATAl")) return false;
    const size_t size = word(p + 8);
    if (size < 36 || size > bytes.size() - p) return false;
    const size_t record = p;
    p += size;
    const uint32_t type = word(record + 32);
    const auto read = [&](size_t offset) { return std::bit_cast<float>(word(record + offset)); };
    const auto put = [&](size_t offset, float value) {
      std::memcpy(bytes.data() + record + offset, &value, sizeof(value));
    };
    // Each board part stores the inverse of its bind transform. Translate
    // that frame with the boxes, including rotated corners and bench doors.
    if (type == part && size >= 292 && size <= 312 && word(record + 12) == size - 12 &&
        std::memcmp(bytes.data() + record + 254, "part_board_", 11) == 0) {
      const auto origin = [&](size_t row) {
        return -(read(row) * read(96) + read(row + 4) * read(100) + read(row + 8) * read(104));
      };
      const float x = origin(48), z = origin(80);
      const float dx = std::abs(x) > 1 ? std::copysign(side, x) : 0;
      const float dz = std::abs(z) > 2000 ? std::copysign(end, z)
                     : std::abs(z) > 1 ? std::copysign(end / 2, z) : 0;
      for (size_t i : {0, 4, 8})
        put(96 + i, read(96 + i) + dx * read(48 + i) + dz * read(80 + i));
      ++parts;
      continue;
    }
    if (type != box || size != 296 || word(record + 12) != 284) continue;
    const float x = read(208), z = read(216), hx = read(48), hz = read(56);
    // The floor, nets and skater volumes share this record type.
    if (std::abs(x) < 1 && std::abs(z) > 3144 && std::abs(z) < 3151 &&
        (hx == 550 || hx == 800) && hz == 100) {
      put(48, hx - side);
      put(216, z - std::copysign(end, z));
    } else if (std::abs(x) > 630 && std::abs(x) < 1520 && std::abs(z) < 3140) {
      if (hx == 100 && hz == 2500) {
        // Uninterrupted side opposite the bench.
        put(56, hz - end);
      } else if ((hx == 135 && hz == 535) || (hx == 100 && hz == 500)) {
        // Keep the bench doors fixed along the ice. Move only the far end.
        put(56, hz - end / 2);
        put(216, z - std::copysign(end / 2, z));
      } else if ((hx == 100 || hx == 120) && hz == 100 && std::abs(z) > 2060) {
        // Translate the rotated corner segments as a unit.
        put(216, z - std::copysign(end, z));
      } else if (!(x < -1300 && std::abs(z) < 1000 &&
                   (hx == 1 || hx == 80 || (hx == 10 && hz == 1100)))) {
        continue;
      }
      put(208, x - std::copysign(side, x));
    } else {
      continue;
    }
    ++changed;
  }
  // Three sets of 47 pieces. Never serve a partial wall from another layout.
  if (changed != 3 * 47 || parts != 3 * 10) return false;
  REXLOG_INFO("[arcade] resized {} player board volumes on {} parts", changed, parts);
  return true;
}

// Transform the in-memory copy of the venue's RW4 geometry. Positions
// are big-endian float3 in centimetres, with Z across the ice. Carry the
// corners in with the boards and taper the displacement out into the stands.
bool nhl::arcade::ResizeVenue(std::vector<uint8_t>& bytes, bool ice) {
  if (bytes.size() < 72 || std::memcmp(bytes.data(), "\x89RW4xb2\0", 8)) return false;
  const auto word = [&](size_t p) {
    return (uint32_t(bytes[p]) << 24) | (uint32_t(bytes[p+1]) << 16) |
           (uint32_t(bytes[p+2]) << 8) | uint32_t(bytes[p+3]);
  };
  const size_t table = word(48), entries = word(32), data = word(68);
  if (table > bytes.size() || entries > (bytes.size() - table) / 24 || data > bytes.size()) return false;
  bool changed = false;
  for (size_t i = 1; i < entries; ++i) {
    const size_t entry = table + 24 * i;
    // Vertex buffer, preceding resource and referenced vertex declaration.
    if (word(entry+20) != 0x20005 || word(entry-4) != 0x10031) continue;
    const size_t desc = word(entry);
    if (desc > bytes.size()-44 || word(entry+8) < 44) continue;
    const size_t stride = word(desc+32) >> 16, count = word(desc+36), index = word(desc+40);
    if (index >= entries || stride < 12) continue;
    const size_t decl = table + 24 * index, fmt = word(decl);
    if (word(decl+20) != 0x20004 || fmt > bytes.size()-24 || word(fmt+16) != 0 || word(fmt+20) != 0x002A23B9)
      continue;
    const size_t start = data + word(entry-24), size = word(entry-16);
    if (start > bytes.size() || size > bytes.size()-start || count > size/stride) continue;
    // The centre square and its narrow crossing strip have distinct UVs.
    // Identify by extent, since the piece order varies between ice meshes.
    constexpr float halfLogo = kLogoSize * 50.f;
    float extentX = 0, extentZ = 0;
    if (ice && (stride == 44 || stride == 52)) {
      for (size_t j = 0; j < count; ++j) {
        const size_t p = start + stride*j;
        extentX = std::max(extentX, std::abs(std::bit_cast<float>(word(p))));
        extentZ = std::max(extentZ, std::abs(std::bit_cast<float>(word(p+8))));
      }
    }
    const bool logo = extentX > 0 && extentX <= halfLogo && extentZ <= halfLogo;
    for (size_t j = 0; j < count; ++j) {
      const size_t p = start + stride*j;
      const auto put = [&](size_t offset, float f) {
        const uint32_t value = std::bit_cast<uint32_t>(f);
        for (int b = 0; b < 4; ++b) bytes[p+offset+b] = uint8_t(value >> (24 - 8*b));
      };
      const float x = std::bit_cast<float>(word(p)), y = std::bit_cast<float>(word(p+4));
      const float z = std::bit_cast<float>(word(p+8));
      if (!(std::abs(x) < 4000 && std::abs(z) < 1900 && y < 550 && y > -1000)) continue;
      // Translate each corner as a unit, tapering outside the glass.
      const float fade = std::min({1.f, (1900 - std::abs(z)) / 450, (4000 - std::abs(x)) / 750, (550 - y) / 200});
      // Keep full seat spacing and both doors within 35 ft of centre.
      // Shorten the straight runs between the benches and the corner arcs.
      constexpr float benchEnd = 1066.8f, cornerStart = 2194.56f;
      const float shift = std::clamp((std::abs(x) - benchEnd) / (cornerStart - benchEnd), 0.f, 1.f);
      const float nx = x - std::copysign(kEndInset * 100 * fade * shift, x);
      // Keep the badge round on the narrower ice. Take the width
      // out between the badge and the side boards, leaving corners intact.
      const float side = ice && std::abs(x) <= benchEnd
          ? std::clamp((std::abs(z) - halfLogo) / 600.f, 0.f, 1.f)
          : std::min(std::abs(z) / 442.f, 1.f);
      const float nz = z - std::copysign(kSideInset * 100 * fade * side, z);
      put(0, nx);
      put(8, nz);
      // UV3 samples the badge or sheet. UV4 carries the crossing stripe.
      // Leave the reflection and lightmap coordinates alone.
      if (ice && (stride == 36 || stride == 44 || stride == 52)) {
        const float u = std::clamp(0.5f - nx / (kLength * 100), 0.001f, 0.999f);
        const float v = std::clamp(0.5f - nz / (kWidth * 100), 0.001f, 0.999f);
        put(12, v);
        put(16, u);
        if (logo) {
          put(36, 0.5f - nx / (2 * halfLogo));
          put(40, 0.5f - nz / (2 * halfLogo));
          if (stride == 52) put(48, v);
        } else if (stride >= 44) {
          put(36, v);
          put(40, u);
        }
      }
      changed = true;
    }
  }
  if (changed) REXLOG_INFO("[arcade] adjusted {} geometry", ice ? "ice" : "stadium");
  return changed;
}
