// NHL_DET_TICKCLOCK=1: drive the guest timer's ns stopwatch from the sim tick, so in-match
// readings of it depend on sim ticks, not on wall time (plan A5;
// documentation/archive/netcode-research/a5-wallclock-readers.md).
//
// The ns stopwatch (0x83BF9248) feeds the ScriptsManager timeline, the FE watchdog, two
// camera hold timers and srand(-1). At match load (the ScriptsManager constructor) it is
// re-based to the next multiple of 2^40 ns above its current reading and held there until
// the match's first A tick (AI0, sub_8340A670), so the load's length does not reach it.
// From that tick on it reads base + ticks since that tick x 16,666,667 ns. The clock only
// jumps forward, and from the constructor on its low 40 bits (the srand seed word
// included) are the same on every run. The ms stopwatch (0x83BF9230) stays on real time:
// frozen between ticks it would stall the 16 ms receive pump and the FE pause/quit
// timeouts.
//
// Still on wall time (open A5 items 3 and 11): the FE's own stopwatches 0x83BCE5B0 (the
// FE pump the scripts' render handshake runs) and 0x83BCE740 (Apt), and the handshake's
// Sleep(1) wait on the render thread. Per the A7 caveat, CRT rand keeps a pre-match seed
// if nothing reseeds it at match start.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/social/chat.h"
#ifdef __APPLE__
REX_EXTERN(__imp__sub_828A0360);
REX_EXTERN(__imp__sub_8265CAD8);
REX_EXTERN(__imp__sub_834D1F98);
REX_EXTERN(__imp__sub_834C6388);
#else
#include "shared/diagnostics/menu_probe.h"
#endif
#include "online/client/spectating/c1.h"
#include "online/client/network/online.h"
#include "online/client/diagnostics/probe.h"

void CamGateMatchStart();  // online/client/netplay/sim_camera_gate.cpp

namespace {

constexpr uint32_t kNsStopwatch = 0x83BF9248;
constexpr uint32_t kInputSystem = 0x83D18BE8;  // NHLInputSystem*, +0x10 active queue
constexpr uint32_t kOnlineQueue = 0x83C17054;  // OnlineControllerUpdateQueue*
// The offline tick generator sub_8360C2A0 counts due ticks from this same stopwatch; fed
// the tick clock it would never see a tick fall due.
constexpr uint32_t kTickGeneratorReturn = 0x8360C2C4;
constexpr uint64_t kNsPerTick = 16666667;
constexpr uint64_t kNsPerRecord = 33333333;  // online stream record = two 60 Hz sim frames

constexpr uint64_t kBaseAlign = 1ull << 40;
// The guest's script timeline clamps a wall-clock delta to 5 frames (5 / 6e-8 ns).
constexpr uint64_t kScriptClampNs = 83333333;

std::atomic<uint64_t> g_ticks{0};
std::atomic<uint64_t> g_base_ns{0}, g_base_tick{0};
std::atomic<bool> g_active{false};
std::atomic<bool> g_held{false};  // re-based, waiting for the match's first A tick
thread_local bool g_scripts_clock_read = false;
uint32_t g_script_last_index = 0;
uint64_t g_script_index_epoch = 0;
uint64_t g_script_base_ns = 0;
uint64_t g_script_last_ns = 0;
// From the match load (ScriptsManager constructor) to the netcode StartMatch the script clock reads 0:
// the stream index there is still the last match's on a copy that played one (0 on a fresh copy).
std::atomic<bool> g_script_held{false};
bool g_script_virtual = false;  // clock domain of ScriptsManager +0x580 (game thread)

bool ScriptClock() {
  static const bool on = [] {
    const char* online = std::getenv("NHL_ONLINE");
    const char* e = std::getenv("NHL_DET_SCRIPTCLOCK");
    const bool enabled = e && *e ? *e != '0' : (online && *online && *online != '0');
    REXLOG_INFO("[det] script clock: {}", enabled ? "on" : "off");
    return enabled;
  }();
  return on;
}

bool ScriptClockForQueue(uint8_t* base) {
  if (!ScriptClock()) return false;
  // Explicit opt-in retains the old behavior for regression comparisons.
  static const bool forced = [] {
    const char* e = std::getenv("NHL_DET_SCRIPTCLOCK");
    return e && *e && *e != '0';
  }();
  if (forced) return true;
  // From an online match load to StartMatch the queue is not the OCUQ yet, but every copy must
  // read the same (held) time: wall time there runs on each copy's own load timing.
  if (g_script_held.load(std::memory_order_acquire)) return true;
  // NHL_ONLINE enables services even in offline modes. Only the OCUQ pop hook
  // advances StreamIndex; offline/replay/post-game queues cannot drive this clock.
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  const uint32_t ocuq = REX_LOAD_U32(kOnlineQueue);
  return input && ocuq && REX_LOAD_U32(input + 0x10) == ocuq;
}

// The first script reads after each match load, for the log: what each copy's scripts saw.
uint32_t g_script_trace = 0;
uint64_t g_script_trace_base = 0;

uint64_t ScriptNsRaw();
uint64_t ScriptNs() {
  const bool held = g_script_held.load(std::memory_order_acquire);
  const uint64_t ns = held ? 0 : ScriptNsRaw();
  if (g_script_trace) {
    --g_script_trace;
    REXLOG_INFO("[det] script clock trace: index {}{}, {} ns ({} records after the load's reading)",
                nhl::probe::StreamIndex(), held ? " (held)" : "", ns,
                double(int64_t(ns - g_script_trace_base)) / double(kNsPerRecord));
  }
  return ns;
}

uint64_t ScriptNsRaw() {
  uint32_t index = nhl::probe::StreamIndex();
  // Preserve forward time if the stream index restarts or an observer restores a checkpoint.
  if (index < g_script_last_index) g_script_index_epoch += uint64_t(g_script_last_index - index) + 1;
  g_script_last_index = index;
  const uint64_t candidate = g_script_base_ns + (g_script_index_epoch + index) * kNsPerRecord;
  if (candidate > g_script_last_ns) g_script_last_ns = candidate;
  static uint32_t reads = 0;
  if ((++reads % 300) == 0) REXLOG_INFO("[det] script clock read: index {}", index);
  return g_script_last_ns;
}

uint64_t VirtualNs() {
  const uint64_t base_ns = g_base_ns.load(std::memory_order_relaxed);
  if (g_held.load(std::memory_order_acquire)) return base_ns;
  return base_ns +
         (g_ticks.load(std::memory_order_relaxed) - g_base_tick.load(std::memory_order_relaxed)) * kNsPerTick;
}

bool TickClock() {
  static const bool on = [] {
    const char* e = std::getenv("NHL_DET_TICKCLOCK");
    const bool v = e && *e && *e != '0';
    if (v) REXLOG_INFO("[det] NHL_DET_TICKCLOCK on: ns stopwatch follows the sim tick");
#ifdef NHL_DET_LOG2
    REXLOG_INFO("[det] NHLLEGACY_DET_LOG2 on: vlogefp uses the deterministic log2f");
#endif
    return v;
  }();
  return on;
}

}  // namespace

// sub_828A0360: the skip check at the top of every sim tick in sub_828ADFD8 (its only caller).
REX_HOOK_RAW(sub_828A0360) {
  if (TickClock()) g_ticks.fetch_add(1, std::memory_order_relaxed);
  nhl::probe::OnSimFrame();  // one hook per guest function: the probe counts frames here
#ifndef __APPLE__
  nhl::menu_probe::Log("tick");
#endif
  nhl::c1::OnSkipCheck(ctx, base);  // faceoff checkpoints: X's first-frame inputs
  const uint32_t skip_object = ctx.r3.u32;
  __imp__sub_828A0360(ctx, base);
  nhl::c1::AfterSkipCheck(ctx, skip_object, base);  // opt-in per-frame skip trace
}

// sub_8265CAD8(stopwatch): EA stopwatch elapsed time, in the stopwatch's units.
REX_HOOK_RAW(sub_8265CAD8) {
  const uint32_t stopwatch = ctx.r3.u32;
  const uint32_t lr = uint32_t(ctx.lr);
  __imp__sub_8265CAD8(ctx, base);
  if (g_scripts_clock_read && stopwatch == kNsStopwatch && ScriptClock()) {
    ctx.r3.u64 = ScriptNs();
    return;
  }
  if (stopwatch != kNsStopwatch || lr == kTickGeneratorReturn || !g_active.load(std::memory_order_acquire))
    return;
  ctx.r3.u64 = VirtualNs();
}

// sub_834D1F98(this): ScriptsManager constructor, run at match load (sub_828AD098 ->
// sub_834D22C0). Re-bases the tick clock and holds it until the first A tick.
REX_HOOK_RAW(sub_834D1F98) {
  const uint32_t scripts_manager = ctx.r3.u32;
  __imp__sub_834D1F98(ctx, base);
  CamGateMatchStart();  // the cut-in shadow starts clear (its reset no longer clears it off the sim)
  // Only an online game's load waits for StartMatch: an offline game (launched with NHL_ONLINE
  // too) has no StartMatch, and its held clock froze the pre-game presentation for 300 A ticks.
  if (ScriptClock() && !nhl::online::InOnlineGame()) {
    g_script_held.store(false, std::memory_order_release);  // a lobby load that never started
    REX_STORE_U64(scripts_manager + 0x580, uint64_t(0));
    g_script_virtual = true;  // the next read rebases +0x580 to the wall clock
    REXLOG_INFO("[det] script clock: match load outside an online game (wall clock)");
  } else if (ScriptClock()) {
    g_script_virtual = true;
    REXLOG_INFO("[det] script clock: match load at stream index {} (last index {}, epoch {}, last {} ns)",
                nhl::probe::StreamIndex(), g_script_last_index, g_script_index_epoch, g_script_last_ns);
    // Every copy's script time starts the same way, whatever it played before: 0 until StartMatch
    // (ScriptClockMatchStart), then the match's stream index. The clock used to carry its epoch and
    // last reading across matches, so on a copy that had played a match the stream index's restart
    // at StartMatch was taken for a step back and the clock went on from the old index: its script
    // time was off from a fresh copy's by the index of its first script read, which follows that
    // copy's load timing (rig trace: a copy with a match to index 20000 read 20001 records at index 50,
    // 49 behind the fresh copies). Suspected in prod 2026-11-23 (match port 17632: objects 13, 22 and 33
    // apart on the first record of play, three groups of copies, until everyone restarted); the rig
    // showed the offset, not a lasting desync from it.
    // NHL_SCRIPT_CLOCK_MATCH_RESET=0: the clock as before (rig contrast). NHL_TEST_SCRIPT_HISTORY=<index>
    // (rig, one copy): the first match load sees the clock and stream index a copy that had played a
    // match up to that index would (the index is reset at StartMatch, just after).
    static const bool reset = [] { const char* v = std::getenv("NHL_SCRIPT_CLOCK_MATCH_RESET"); return !v || *v != '0'; }();
    static const uint32_t history = [] { const char* v = std::getenv("NHL_TEST_SCRIPT_HISTORY"); return v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u; }();
    static bool history_done = false;
    if (history && !history_done) {
      history_done = true;
      nhl::probe::SetStreamIndex(history);
      g_script_last_index = history;
      g_script_last_ns = uint64_t(history) * kNsPerRecord;
      REXLOG_INFO("[det] script clock: test history, as after a match that ended at index {}", history);
    }
    if (reset) {
      g_script_held.store(true, std::memory_order_release);
      g_script_base_ns = 0;
      g_script_index_epoch = 0;
      g_script_last_index = 0;
      g_script_last_ns = 0;
      REX_STORE_U64(scripts_manager + 0x580, uint64_t(0));
      g_script_trace_base = 0;
    } else {
      g_script_base_ns = 0;
      g_script_trace_base = ScriptNs();
      REX_STORE_U64(scripts_manager + 0x580, g_script_trace_base);
    }
    g_script_trace = 12;
  }
  if (!TickClock()) return;
  const uint64_t ticks = g_ticks.load(std::memory_order_relaxed);
  uint64_t cur;
  if (g_active.load(std::memory_order_acquire)) {
    cur = VirtualNs();
  } else {
    PPCContext real = ctx;  // the real reading, read the way the guest does
    real.r3.u64 = kNsStopwatch;
    real.lr = 0;
    __imp__sub_8265CAD8(real, base);
    cur = real.r3.u64;
  }
  const uint64_t rebased = (cur + kBaseAlign - 1) & ~(kBaseAlign - 1);
  g_base_ns.store(rebased, std::memory_order_relaxed);
  g_held.store(true, std::memory_order_release);
  g_active.store(true, std::memory_order_release);
  REXLOG_INFO("[det] tick clock re-based at sim tick {}: {} ns -> {} ns, held until the first A tick", ticks, cur,
              rebased);
}

// Scope the virtual stopwatch to ScriptsManager's wall-clock delta read only.
REX_HOOK_RAW(sub_834C6388) {
  const bool was_scripts_clock_read = g_scripts_clock_read;
  const bool stream = ScriptClockForQueue(base);
  if (stream != g_script_virtual) {
    // The previous timestamp must use the same clock as the upcoming delta read.
    // Otherwise switching queues subtracts wall time from stream time (or vice
    // versa), causing an unsigned jump and the guest's five-frame delta clamp.
    const uint32_t manager = ctx.r3.u32;
    uint64_t now;
    if (stream) {
      now = ScriptNs();
    } else {
      PPCContext real = ctx;
      real.r3.u64 = kNsStopwatch;
      __imp__sub_8265CAD8(real, base);
      // Preserve the optional global tick-clock override too (normally off).
      now = g_active.load(std::memory_order_acquire) ? VirtualNs() : real.r3.u64;
    }
    REX_STORE_U64(manager + 0x580, now);
    g_script_virtual = stream;
    REXLOG_INFO("[det] script clock domain: {} at stream index {}", stream ? "stream" : "wall",
                nhl::probe::StreamIndex());
  }
  // Offline wall clock: the guest clamps the script timeline step to 5 frames and stores
  // `now` as the last timestamp, so a host hitch longer than that loses the rest of the
  // delta and the script timeline falls behind the tick-driven faceoff flow. When the
  // guest stepped by the clamp, put the last timestamp back to last + 5 frames so the
  // next call sees the remainder and the script catches up over the following ticks.
  const uint32_t manager = ctx.r3.u32;
  const bool carry = !stream && !TickClock();
  uint64_t last_ns = 0;
  uint32_t ring_before = 0;
  if (carry) {
    last_ns = REX_LOAD_U64(manager + 0x580);
    ring_before = REX_LOAD_U32(manager + 0xD4);
  }
  g_scripts_clock_read = stream;
  __imp__sub_834C6388(ctx, base);
  g_scripts_clock_read = was_scripts_clock_read;
  if (carry) {
    static uint32_t calls = 0, big = 0;
    ++calls;
    const uint64_t now_ns = REX_LOAD_U64(manager + 0x580);
    const uint32_t ring_after = REX_LOAD_U32(manager + 0xD4);
    const uint32_t step_bits = REX_LOAD_U32(manager + 0xAC + 4 * ring_before);
    float step = 0.f;
    std::memcpy(&step, &step_bits, sizeof(step));
    const uint64_t delta = now_ns > last_ns ? now_ns - last_ns : 0;
    if (calls <= 3 || calls % 600 == 0 || (delta > 50000000ull && big < 20)) {
      if (delta > 50000000ull) ++big;
      REXLOG_INFO("[det] script clock call {}: delta_ms={:.1f} ring {}->{} step={:.3f} (big {})",
                  calls, double(delta) / 1e6, ring_before, ring_after, step, big);
    }
    if (calls >= 4 && calls <= 14) {
      float ring[10];
      for (int i = 0; i < 10; ++i) {
        const uint32_t bits = REX_LOAD_U32(manager + 0xAC + 4 * i);
        std::memcpy(&ring[i], &bits, sizeof(float));
      }
      REXLOG_INFO("[det] ring dump call {}: {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f}",
                  calls, ring[0], ring[1], ring[2], ring[3], ring[4], ring[5], ring[6], ring[7], ring[8], ring[9]);
    }
    if (ring_after != ring_before && delta > kScriptClampNs && step >= 4.99f) {
      REX_STORE_U64(manager + 0x580, last_ns + kScriptClampNs);
      static uint32_t carried = 0;
      if (++carried <= 12 || carried % 50 == 0)
        REXLOG_INFO("[det] script clamp carried: delta_ms={:.1f} remainder_ms={:.1f} step={:.2f} (carry {})",
                    double(delta) / 1e6, double(delta - kScriptClampNs) / 1e6, step, carried);
    }
  }
}

// The netcode StartMatch installed the match's input queue and the stream index is 0 again
// (online/client/diagnostics/probe.cpp, sub_8360E098): script time runs from here, index x 33.3 ms.
// Only a held clock (a match load since) starts over: sub_8360E098 also runs as a match ends, while
// the post-game scripts still read the clock, and there it must keep running forward.
// The constructor, sub_8360E098 and the script reads all run on the game thread (one thread id
// for all three in player logs), so the plain state needs no lock.
void nhl::det::ScriptClockMatchStart() {
  if (ScriptClock()) {
    REXLOG_INFO("[det] script clock: stream index reset (last index {}, epoch {}, last {} ns{})", g_script_last_index,
                g_script_index_epoch, g_script_last_ns, g_script_held.load() ? ", held" : "");
    g_script_trace = 12;
  }
  if (!g_script_held.load(std::memory_order_acquire)) return;
  g_script_index_epoch = 0;
  g_script_last_index = 0;
  g_script_last_ns = 0;
  g_script_held.store(false, std::memory_order_release);
  REXLOG_INFO("[det] script clock runs from stream index 0 (match start)");
}

namespace {
// A match load with no StartMatch after it (an offline game) must not keep script time at 0: after
// 300 A ticks (about 10 s) of a held clock it runs from the stream index as it is.
void ScriptClockFallback() {
  static uint32_t held_ticks = 0;
  if (!g_script_held.load(std::memory_order_acquire)) {
    held_ticks = 0;
    return;
  }
  if (++held_ticks < 300) return;
  held_ticks = 0;
  g_script_index_epoch = 0;
  g_script_last_index = nhl::probe::StreamIndex();
  g_script_last_ns = 0;
  g_script_held.store(false, std::memory_order_release);
  REXLOG_WARN("[det] script clock: no match start 300 A ticks after the match load; runs from stream index {}",
              g_script_last_index);
}
}  // namespace

void OnATick() {
  nhl::chat::OnSimTick();  // the match is still being played (the global chat room stays closed)
  ScriptClockFallback();
  if (!g_held.load(std::memory_order_acquire)) return;
  const uint64_t ticks = g_ticks.load(std::memory_order_relaxed);
  g_base_tick.store(ticks, std::memory_order_relaxed);
  g_held.store(false, std::memory_order_release);
  const uint64_t ns = g_base_ns.load(std::memory_order_relaxed);
  REXLOG_INFO("[det] tick clock runs from the first A tick (sim tick {}): {} ns, low 40 bits {:010X}", ticks, ns,
              ns & (kBaseAlign - 1));
}
