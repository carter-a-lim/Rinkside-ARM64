// Sim-pass determinism, experiment A8 (documentation/archive/netcode-plan-detail.md, the A8 camera-gating note):
// on in online games (see g_gate), NHL_DET_CAMGATE=1 elsewhere. Makes "a cut-in camera is
// live" depend only on sim-thread state that every copy shares.
//
// UIN (sub_8351C178) skips all human input on A ticks where NHLCameras vfn 0x280
// (sub_83462E58: cut-in id +0x1A0 != 0 and cut-in camera +0x14 != null) is true, and the
// B-tick ScriptsManager (0x834D2AB8) reads it too. Two things make that per copy:
// - the render thread's camera update (vfn 0x28) zeroes +0x1A0 and clears the kill flag
//   +0x1C8 at render-timed moments, outside the camera lock;
// - the pre-faceoff cut-in (sub_834C6C90) is never created on a copy whose own profile
//   camera (vfn 0x1E8, +0x1BC) is Broadcast (5) or TrueBroadcast (0xB).
// With the switch on, inside a sim pass:
// - vfn 0x280 returns a shadow flag instead, set by vfn 0xC4 (sub_834677A0) with a non-zero
//   id and cleared by vfn 0xC4(0), by vfn 0x34 (sub_83467988) while play runs
//   (AD 0x83C87508 +0xC9 == 0) and by the camera reset sub_83454748;
// - sub_834C6C90 sees a non-broadcast camera id, so every copy creates and clears the
//   pre-faceoff cut-in on the same ticks. A Broadcast/TrueBroadcast player now sees the
//   pre-faceoff camera like everyone else.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/spectating/observer.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/network/online.h"
#include "online/client/diagnostics/probe.h"

#ifdef __APPLE__
REX_EXTERN(__imp__sub_83462E58);
REX_EXTERN(__imp__sub_834677A0);
REX_EXTERN(__imp__sub_83467988);
REX_EXTERN(__imp__sub_83454748);
REX_EXTERN(__imp__sub_834C6C90);
REX_EXTERN(__imp__sub_83462FE0);
#endif

namespace {

constexpr uint32_t kStoppage = 0x83C87508 + 0xC9;  // AD byte: play stopped

// On in every online game (NHL_ONLINE set, as the launcher's Play does): without it a
// Team Play / EASHL lobby can split in two at the opening faceoff. A human who moves during
// the pre-faceoff cut-in is applied on the copies where the cut-in is already gone (a
// Broadcast camera, or a render thread that cleared it a frame early) and ignored on the
// others, so the line-up differs from the first tick (prod 2026-11-07, game 2228: two of
// seven copies out of step at the first sync record, two skaters offset by 0.2-0.35 with
// identical speeds). Every copy has to run it. NHL_DET_CAMGATE=1 / =0 forces it on / off.
const bool g_gate = [] {
  if (const char* v = std::getenv("NHL_DET_CAMGATE"); v && *v) return std::strcmp(v, "0") != 0;
  const char* online = std::getenv("NHL_ONLINE");
  return online && *online && std::strcmp(online, "0") != 0;
}();

std::atomic<bool> g_cut_in{false};  // the reset can run off the sim thread
// Sim thread only.
thread_local bool t_pre_faceoff = false;
uint64_t g_gate_reads = 0, g_gated = 0, g_differs = 0;
// Since the last desync-trace record (CamGateTakeCounts): sim reads that were gated, and reads
// where this copy's own camera disagreed with the shared flag. Sim thread only.
uint32_t g_rec_gated = 0, g_rec_differs = 0;

// Shared release (online team games). The shadow flag ignores every per-copy way a cut-in ends,
// and during a stoppage (AD+0xC9 set) nothing else clears it before GAME_ON. So a cut-in that
// started then (a penalty call, prod 2026-11-18) kept every human's input ignored until the next
// faceoff while the screen showed play: the skater coasted and his arrow went away. Each copy now
// publishes "my own camera has no cut-in" (kEndedBit, in its flag word in the shared input
// stream, as story_barrier.cpp does), and the gate opens on the first read where every valid slot
// of the record being simulated shows it: the same read on every copy. A copy's bit counts only
// kSettleRecords after the cut-in started, so bits still in flight from an earlier cut-in cannot
// open a new one. A copy whose camera never ends it keeps everyone gated, as before.
// Bit 0x08000000: no constant passed to the flag functions sets, clears or tests it (the same
// census as story_barrier.cpp's bits).
constexpr uint32_t kEndedBit = 0x08000000;
constexpr uint32_t kSettleRecords = 10;      // ~333 ms; the flag word reaches the stream in 1-3
constexpr uint32_t kInputSystem = 0x83D18BE8;  // u32: NHLInputSystem (+0x14 staged flags)
constexpr uint32_t kNhlLocal = 0x83D18BEC;     // u32: NhlLocal (+0x1C0 + 8 x slot: own flag word)
constexpr uint32_t kLocalSlot = 0x83D18BF1;    // u8
uint32_t g_cut_in_start = 0;                   // stream index of the shadow's last set (sim)
uint32_t g_released = 0;

bool SharedRelease() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_CAMGATE_RELEASE");
    if (v && *v) return std::strcmp(v, "0") != 0;
    return true;
  }();
  return on && nhl::online::TeamPlayGame();
}

void PublishEnded(uint8_t* base, bool ended) {
  // A mid-match joiner's copy plays its slot: the others wait on its bit too (story_barrier.cpp).
  if (nhl::observer::On() && !nhl::midjoin::Playing()) return;
  const uint32_t local = REX_LOAD_U32(kNhlLocal);
  if (!local) return;
  const uint32_t entry = local + 0x1C0 + 8 * uint32_t(REX_LOAD_U8(kLocalSlot));
  if (!REX_LOAD_U8(entry + 4)) return;
  const uint32_t old = REX_LOAD_U32(entry), v = ended ? old | kEndedBit : old & ~kEndedBit;
  if (v != old) REX_STORE_U32(entry, v);
}

bool AllEnded(uint8_t* base) {
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  if (!input) return false;
  bool any = false;
  for (uint32_t i = 0; i < 12; ++i) {
    const uint32_t entry = input + 0x14 + 8 * i;
    if (!REX_LOAD_U8(entry + 4)) continue;
    any = true;
    if (!(REX_LOAD_U32(entry) & kEndedBit)) return false;
  }
  return any;
}

}  // namespace

// vfn 0x280: a cut-in camera is live.
extern "C" REX_FUNC(sub_83462E58) {
  __imp__sub_83462E58(ctx, base);
  if (!g_gate || !InSimPass()) return;
  const bool live = ctx.r3.u8 != 0;
  bool cut_in = g_cut_in.load(std::memory_order_relaxed);
  if (SharedRelease()) {
    const uint32_t index = nhl::probe::StreamIndex();
    const bool settled = cut_in && index - g_cut_in_start >= kSettleRecords;
    PublishEnded(base, settled && !live);
    if (settled && AllEnded(base)) {
      g_cut_in.store(false, std::memory_order_relaxed);
      cut_in = false;
      if (++g_released <= 8 || g_released % 100 == 0)
        REXLOG_INFO("[det] camgate: every copy's cut-in ended, input back at index {} (set at {}, {} times)", index,
                    g_cut_in_start, g_released);
    }
  }
  ++g_gate_reads;
  g_gated += cut_in;
  g_differs += live != cut_in;
  g_rec_gated += cut_in;
  g_rec_differs += live != cut_in;
  if (g_gate_reads % 600 == 0)
    REXLOG_INFO("[det] camgate: {} sim reads, {} gated, {} where the camera itself said otherwise", g_gate_reads,
                g_gated, g_differs);
  ctx.r3.u64 = cut_in;
}

// These three are hooked in shared/gameplay/camera_director_lock.cpp, which runs them inside its lock;
// each calls the original itself.
// vfn 0xC4(id, target, extra, mode): create (id != 0) or destroy the cut-in.
void CamGateCutIn(PPCContext& ctx, uint8_t* base) {
  const bool create = ctx.r4.u32 != 0;
  __imp__sub_834677A0(ctx, base);
  if (g_gate && InSimPass()) {
    if (create) g_cut_in_start = nhl::probe::StreamIndex();
    g_cut_in.store(create, std::memory_order_relaxed);
  }
}

// vfn 0x34: AI1's per-tick cut-in kill.
void CamGateCutInKill(PPCContext& ctx, uint8_t* base) {
  __imp__sub_83467988(ctx, base);
  if (g_gate && InSimPass() && REX_LOAD_U8(kStoppage) == 0) g_cut_in.store(false, std::memory_order_relaxed);
}

// Camera reset (construction and re-init): zeroes +0x1A0 and +0x14. It also runs on the render
// thread, at render-timed moments that differ per copy: clearing the shared flag there let one
// copy apply human input on ticks the others still gated. Only a reset inside a sim pass
// clears it; the match load and StartMatch (CamGateMatchStart) clear it on every copy.
void CamGateReset(PPCContext& ctx, uint8_t* base) {
  __imp__sub_83454748(ctx, base);
  if (!g_gate) return;
  if (InSimPass()) {
    g_cut_in.store(false, std::memory_order_relaxed);
    return;
  }
  static std::atomic<uint32_t> ignored{0};
  const uint32_t n = ++ignored;
  if (n <= 8 || n % 100 == 0)
    REXLOG_INFO("[det] camgate: camera reset off the sim pass left the shared flag alone (cut-in {}, {} times)",
                g_cut_in.load(std::memory_order_relaxed) ? "on" : "off", n);
}

// Match load (ScriptsManager constructor) and netcode StartMatch: the same point on every copy.
void CamGateMatchStart() {
  if (g_gate) g_cut_in.store(false, std::memory_order_relaxed);
}

extern "C" REX_FUNC(sub_834C6C90) {
  t_pre_faceoff = g_gate && InSimPass();
  __imp__sub_834C6C90(ctx, base);
  t_pre_faceoff = false;
}

// vfn 0x1E8: the requested (profile) camera id. sub_834C6C90 only tests it against 5/0xB.
extern "C" REX_FUNC(sub_83462FE0) {
  __imp__sub_83462FE0(ctx, base);
  nhl::observer::NoteCamera(ctx.r3.u32, g_gate);
  if (t_pre_faceoff && (ctx.r3.u32 == 5 || ctx.r3.u32 == 0xB)) ctx.r3.u64 = 1;
  // The observer's camera (online/client/spectating/observer_camera.cpp) keeps +0x1BC out of {5, 0xB}; this
  // covers a profile's broadcast id until its first frame rewrites the field.
  if (nhl::observer::On() && (ctx.r3.u32 == 5 || ctx.r3.u32 == 0xB)) ctx.r3.u64 = 2;
}

// For the desync trace's spare record byte: low nibble = gated sim reads since the last record,
// high nibble = reads where this copy's camera said otherwise (each saturating at 15). Copies
// that part at a faceoff with different nibbles gated human input on different ticks.
uint8_t CamGateTakeCounts() {
  const uint32_t g = g_rec_gated < 15 ? g_rec_gated : 15, d = g_rec_differs < 15 ? g_rec_differs : 15;
  g_rec_gated = g_rec_differs = 0;
  return uint8_t(g | (d << 4));
}
