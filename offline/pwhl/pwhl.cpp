// PWHL expansion: host helpers for the changed game functions (offline/pwhl/pwhl.h, documentation/game/pwhl.md).
//
// Every address here is from the PWHL update's 0.33.7 Windows byte patches, mapped back to the guest code they
// changed; the behaviour is the update's, except where a comment says otherwise.

#include "offline/pwhl/pwhl.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/netplay.h"
#include "online/client/spectating/observer.h"
#include "online/client/network/online.h"

namespace nhl::pwhl {
namespace {

std::atomic<uint32_t> g_mask{0};

// No Escape: the skaters each side keeps from a penalty to the next face-off. Sim thread only, but the front end's
// rule message clears it (between matches), hence the mutex.
struct NoEscapeState {
  uint32_t penalized[2] = {};  // bit = roster index (0..19) of a player sent to the box this stoppage
  uint8_t lock_count[2] = {};  // 3 or 4: the lineup to restore at the face-off
  uint32_t lock[2][4] = {};    // guest player pointers (as the game stores them, big-endian values here host order)
};
std::mutex g_ne_mutex;
NoEscapeState g_ne;

// Game state (fixed guest addresses, the update's).
constexpr uint32_t kTeamObjects = 0x83C1D26C;  // + 4 * side: the side's on-ice object (+0x124 lock flag, +0x128 slots)
constexpr uint32_t kOnIce = 0x83C87644;        // + 24 * side: 5 skater pointers
constexpr uint32_t kLineup = 0x83C875E4;       // + 24 * side: 5 lineup pointers, roles at + 0x30
constexpr uint32_t kRoles = 0x83C87614;        // + 24 * side: 5 roles
constexpr uint32_t kStrength = 0x83C876C4;     // + 4 * side: skaters the side may dress
constexpr uint32_t kPlayState = 0x83C876B8;    // 238 / 255: a stoppage state (high puck rule off there)
constexpr uint32_t kPlayFlag = 0x83C876C0;
constexpr uint32_t kCamera = 0x83C1D220;

bool Offline() {
  return !nhl::online::InOnlineGame() && !nhl::netplay::Active() && !nhl::observer::Active();
}

bool ValidPlayer(uint32_t p) { return p != 0 && p < 0xDFFFFFC0u; }

float LoadF32(uint8_t* base, uint32_t addr) {
  const uint32_t bits = REX_LOAD_U32(addr);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

}  // namespace

// Dev: NHL_PWHL_RULES=<mask> plays those rules whatever the front end sent (still offline only).
int ForcedMask() {
  static const int forced = [] {
    const char* v = std::getenv("NHL_PWHL_RULES");
    return v && *v ? std::atoi(v) & 7 : -1;
  }();
  return forced;
}

// One log line per rule action (a rig counts them), at most 200 per run.
void LogAction(const char* what, uint32_t a, uint32_t b) {
  static std::atomic<int> lines{0};
  if (lines.fetch_add(1) < 200) REXLOG_INFO("[pwhl] rule {}: {} {}", what, a, b);
}

uint32_t RuleMask() {
  const int forced = ForcedMask();
  return forced >= 0 ? uint32_t(forced) : g_mask.load(std::memory_order_relaxed);
}

bool RuleOn(uint32_t rule) { return (RuleMask() & rule) && Offline(); }

bool TakeRuleMessage(uint32_t id, uint32_t arg) {
  if (id - 0x5060u > 7u || arg != 2) return false;
  EndJailbreak();
  const uint32_t mask = id - 0x5060u;
  const uint32_t was = g_mask.exchange(mask);
  {
    std::lock_guard lock(g_ne_mutex);
    g_ne = {};
  }
  if (mask != was)
    REXLOG_INFO("[pwhl] rules: Jailbreak {}, No Escape {}, high-sticking the puck {}{}", (mask & kJailbreak) ? "on" : "off",
                (mask & kNoEscape) ? "on" : "off", (mask & kHighPuck) ? "on" : "off",
                mask && !Offline() ? " (online: not played)" : "");
  return true;
}

uint32_t FullTeamId(uint32_t key, uint32_t team) { return (key & 0xFF) == (team & 0xFF) ? team : key; }

uint32_t LoadLe16(uint8_t* base, uint32_t addr) { return REX_LOAD_U8(addr) | uint32_t(REX_LOAD_U8(addr + 1)) << 8; }

uint32_t TeamArena(uint8_t* base, uint32_t record) {
  const uint32_t low = REX_LOAD_U8(record + 9), wide = LoadLe16(base, record + 0x92);
  return (wide & 0xFF) == low ? wide : low;
}

void StoreLe16(uint8_t* base, uint32_t addr, uint32_t value) {
  REX_STORE_U8(addr, uint8_t(value));
  REX_STORE_U8(addr + 1, uint8_t(value >> 8));
}

void StoreLe32(uint8_t* base, uint32_t addr, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) REX_STORE_U8(addr + i, uint8_t(value >> (8 * i)));
}

uint32_t CacheCapacity(uint32_t r11, uint32_t r30) { return std::max({r11, r30, 1104u}); }

bool JailbreakGoal(uint8_t* base, uint32_t team) {
  if (team > 1 || !RuleOn(kJailbreak)) return false;
  return int32_t(REX_LOAD_U32(kStrength + 4 * team)) < int32_t(REX_LOAD_U32(kStrength + 4 * (1 - team)));
}

void HighPuck(PPCContext& ctx, uint8_t* base) {
  if (!RuleOn(kHighPuck) || ctx.r3.u32 != 1 || REX_LOAD_U8(kPlayFlag) != 0) return;
  const uint32_t state = REX_LOAD_U32(kPlayState);
  if (state == 238 || state == 255) return;
  ctx.r3.u64 = ctx.r4.u64 = ctx.r5.u64 = 0;
  LogAction("high puck: play goes on, state", state, 0);
}

// sub_83322870 sends player r20 of side r3 to the box (the bl to sub_83311140).
void NoEscapeMark(PPCContext& ctx, uint8_t* base) {
  (void)base;
  if (!RuleOn(kNoEscape) || ctx.r3.u32 > 1 || ctx.r20.u32 > 19) return;
  std::lock_guard lock(g_ne_mutex);
  g_ne.penalized[ctx.r3.u32] |= 1u << ctx.r20.u32;
  LogAction("No Escape: penalized (side, roster index)", ctx.r3.u32, ctx.r20.u32);
}

// sub_83324440, after the stoppage's penalties went in the box: the penalized side's skaters stay on.
void NoEscapeLock(PPCContext& ctx, uint8_t* base) {
  (void)ctx;
  if (!RuleOn(kNoEscape)) return;
  std::lock_guard lock(g_ne_mutex);
  for (uint32_t side = 0; side < 2; ++side) {
    uint32_t taken = std::exchange(g_ne.penalized[side], 0);
    if (!taken) continue;
    g_ne.lock_count[side] = 0;
    const uint32_t obj = REX_LOAD_U32(kTeamObjects + 4 * side);
    if (!obj || obj >= 0xDFFFFE00u) continue;
    const uint32_t on_ice = kOnIce + 24 * side, lineup = kLineup + 24 * side;
    const uint32_t strength = REX_LOAD_U32(kStrength + 4 * side);
    // A skater still on the ice, not one of the penalized (each counted once).
    auto keep = [&](uint32_t p, uint32_t* index) {
      if (!ValidPlayer(p)) return false;
      const uint32_t i = uint32_t(REX_LOAD_U8(p + 0x39)) - side * 20;
      if (i > 19 || (taken & (1u << i))) return false;
      taken |= 1u << i;
      *index = i;
      return true;
    };
    if (strength == 3) {
      uint32_t n = 0, index = 0;
      for (uint32_t k = 0; k < 5 && n < 3; ++k) {
        const uint32_t p = REX_LOAD_U32(on_ice + 4 * k);
        if (keep(p, &index)) g_ne.lock[side][n++] = p;
      }
      if (n == 3) g_ne.lock_count[side] = 3;
      LogAction("No Escape: skaters kept at 3 (side, kept)", side, n);
      continue;
    }
    REX_STORE_U8(obj + 0x124, 1);
    uint32_t slot[5], ptr[5];
    for (uint32_t k = 0; k < 5; ++k) {
      const uint32_t p = REX_LOAD_U32(on_ice + 4 * k);
      uint32_t index = 0;
      if (keep(p, &index)) {
        slot[k] = index + side * 20;
        ptr[k] = p;
      } else {
        slot[k] = 0xFFFFFFFFu;
        ptr[k] = 0;
      }
    }
    // Close the gaps: the last kept skaters move into the first empty slots.
    for (int i = 0, j = 4; i < j;) {
      if (slot[i] != 0xFFFFFFFFu) {
        ++i;
      } else if (slot[j] == 0xFFFFFFFFu) {
        --j;
      } else {
        slot[i] = slot[j], ptr[i] = ptr[j];
        slot[j] = 0xFFFFFFFFu, ptr[j] = 0;
        --j;
      }
    }
    if (strength == 4) {
      slot[4] = 0xFFFFFFFFu;
      ptr[4] = 0;
    }
    for (uint32_t k = 0; k < 5; ++k) {
      REX_STORE_U32(obj + 0x128 + 4 * k, slot[k]);
      REX_STORE_U32(lineup + 4 * k, ptr[k]);
    }
    REX_STORE_U32(obj + 0x13C, 0xFFFFFFFFu);
    if (strength == 4 && slot[3] != 0xFFFFFFFFu) {
      std::copy(ptr, ptr + 4, g_ne.lock[side]);
      g_ne.lock_count[side] = 4;
    }
    LogAction("No Escape: lineup locked (side, strength)", side, strength);
  }
}

// sub_834096A0's start (the face-off's line setup): the kept skaters go back in the lineup.
void NoEscapeApply(uint8_t* base) {
  if (!RuleOn(kNoEscape)) return;
  std::lock_guard lock(g_ne_mutex);
  for (uint32_t side = 0; side < 2; ++side) {
    const uint32_t count = std::exchange(g_ne.lock_count[side], 0);
    if ((count != 3 && count != 4) || REX_LOAD_U32(kStrength + 4 * side) != count) continue;
    const uint32_t lineup = kLineup + 24 * side, roles = kRoles + 24 * side;
    if (count == 4) {
      for (uint32_t k = 0; k < 4; ++k) {
        REX_STORE_U32(lineup + 4 * k, g_ne.lock[side][k]);
        REX_STORE_U32(roles + 4 * k, k + 1);
      }
      REX_STORE_U32(lineup + 16, 0);
      REX_STORE_U32(roles + 16, 0xFFFFFFFEu);
      LogAction("No Escape: face-off lineup restored (side, skaters)", side, 4);
      continue;
    }
    bool used[5];
    int n = 0;
    for (uint32_t k = 0; k < 5; ++k) {
      used[k] = uint8_t(REX_LOAD_U8(roles + 4 * k + 3) - 1) < 5;
      n += used[k];
    }
    if (n != 3) continue;
    for (uint32_t k = 0, next = 0; k < 5; ++k) REX_STORE_U32(lineup + 4 * k, used[k] ? g_ne.lock[side][next++] : 0);
    LogAction("No Escape: face-off lineup restored (side, skaters)", side, 3);
  }
}

// The chinstrap mesh for shell `shell`: shell + 30 when the player wears a Cage (visortype 3) and the shell has one.
// `record` is the player record sub_83614DA8 left in r11; `second_copy` its cr0.gt (which copy the shell came from).
uint32_t CageShell(uint8_t* base, uint32_t shell, uint32_t record, bool second_copy) {
  constexpr uint32_t kShellsWithCage = 0x3BDF9C2;
  if (shell > 25 || !(kShellsWithCage & (1u << shell))) return shell;
  return REX_LOAD_U8(record + (second_copy ? 0x3375 : 0x2B5)) == 3 ? shell + 30 : shell;
}

// sub_829EF510 projected a point to the screen at r1+80 (x) / r1+84 (y), 0..1. What it answers depends on the call:
// - from sub_829B7060's net probe (LR 0x829B71B4): 4 bits, which sides of the centre clock's box the point is on;
// - from its puck tests (LR 0x829B7164 / 0x829B717C): bit 0 under the corner clock, bit 2 under the centre clock;
// - any other: bit 0 under the corner clock (as the game always did).
uint32_t ScreenTest(uint8_t* base, uint32_t r1) {
  const float x = LoadF32(base, r1 + 80), y = LoadF32(base, r1 + 84);
  const uint32_t tag = REX_LOAD_U32(r1 + 104);
  if (tag == 0x829B71B4) {
    if (std::isnan(x) || std::isnan(y)) return 0;
    return (x >= 0.313f ? 1u : 0u) | (x < 0.687f ? 2u : 0u) | (y >= -0.012f ? 4u : 0u) | (y < 0.123f ? 8u : 0u);
  }
  // The corner box with the game's own bounds (the same constants the game's code reads).
  uint32_t hit = x > LoadF32(base, 0x8234DC68) && x < LoadF32(base, 0x8204DC88) && y > LoadF32(base, 0x8204DC84) &&
                         y < LoadF32(base, 0x8238F600)
                     ? 1u
                     : 0u;
  if ((tag == 0x829B7164 || tag == 0x829B717C) && x > 0.245f && x < 0.755f && y > -0.025f && y < 0.19f) hit |= 4;
  return hit;
}

// sub_829B7060 after its puck test (r31 = the mask so far): each side's skaters under the corner clock (the game's
// test), and each net under the centre clock (the 8 corners of the net's box, projected).
void HudSides(PPCContext& ctx, uint8_t* base) {
  uint32_t mask = ctx.r31.u32 & 0xFF;
  const uint32_t point = ctx.r1.u32 + 96;
  for (uint32_t side = 0; side < 2; ++side) {
    if (!(mask & 1)) {
      ctx.r3.u64 = side;
      ctx.r4.u64 = 0;
      ctx.lr = 0x829B7194;
      sub_83384D30(ctx, base);
      if (ctx.r3.u32 != 0) {
        ctx.r3.u64 = point;
        ctx.r4.u64 = side;
        ctx.r5.u64 = 0;
        ctx.lr = 0x829B71E8;
        sub_83384E18(ctx, base);
        ctx.lr = 0x829B71EC;
        sub_829EF510(ctx, base);
        mask |= ctx.r3.u32 & 0xFF;
      }
    }
    if (!(mask & 6)) {
      uint32_t sides = 0;
      for (uint32_t i = 0; i < 8; ++i) {
        uint32_t z = (i & 4) ? 0x41E12546u : 0x41D90481u;  // 28.1432 / 27.1272 (the net's depth)
        if (side) z ^= 0x80000000u;
        REX_STORE_U32(point, (i & 1) ? 0xBF6A161Eu : 0x3F6A161Eu);  // -/+ 0.9144 (half the net's width)
        REX_STORE_U32(point + 4, (i & 2) ? 0x3F9C0EBFu : 0u);       // 0 / 1.2192 (its height)
        REX_STORE_U32(point + 8, z);
        REX_STORE_U32(point + 12, 0x3F800000u);  // w = 1
        ctx.r3.u64 = point;
        ctx.lr = 0x829B71B4;
        sub_829EF510(ctx, base);
        sides |= ctx.r3.u32;
        if (sides == 0xF) {
          mask |= 2;
          break;
        }
      }
    }
  }
  ctx.r31.u64 = mask;
}

// sub_829BCC18 (the HUD state's serializer), after its TRANSPARENCY field: CENTER = 0 the centre is clear, 1 a net
// is under it, 2 the puck. The score clock's script moves to the corner on 1 / 2 (the PWHL overlays read it; one
// that doesn't ignores the field).
void AddCenterField(PPCContext& ctx, uint8_t* base) {
  ctx.r1.u64 = ctx.r1.u32 - 128;
  const uint32_t name = ctx.r1.u32 + 0x58, key = ctx.r1.u32 + 0x50;
  const char text[8] = {'C', 'E', 'N', 'T', 'E', 'R', 0, 0};
  for (uint32_t i = 0; i < 8; ++i) REX_STORE_U8(name + i, uint8_t(text[i]));
  ctx.r3.u64 = key;
  ctx.r4.u64 = name;
  sub_8247F328(ctx, base);
  ctx.r3.u64 = std::min<uint32_t>(REX_LOAD_U8(ctx.r31.u32 + 246) >> 1, 2);
  sub_82478EB8(ctx, base);
  ctx.r5.u64 = ctx.r3.u64;
  ctx.r4.u64 = key;
  ctx.r3.u64 = ctx.r30.u64;
  sub_82465510(ctx, base);
  ctx.r3.u64 = REX_LOAD_U32(key);
  sub_8247E1A8(ctx, base);
  ctx.r1.u64 = ctx.r1.u32 + 128;
}

}  // namespace nhl::pwhl
