// Sim-pass determinism, experiment D11 (documentation/archive/netcode-plan-detail.md, the D11 job census):
// NHL_DET_SYNCJOBS=1 runs every EA::Jobs job kicked inside a sim pass during live play
// (game sub-state 1) at once, on the sim thread, so every sim-state write lands on that
// thread in submission order. Load, intro, pause and the other sub-states keep the workers
// (D11 patch 1's scope caveat). Each report logs the deepest nesting of synchronous runs
// and the most guest stack they used, measured from the sim pass's entry.
//
// Every job start, dependency release, continuation, child add and ForEach ends in the
// kick sub_826FFA00(scheduler, job). With the scheduler's byte +0xFA1 set the kick runs the
// job itself (context from sub_826FFB50, run sub_826FF030, release sub_826FFBA8); this build
// never sets the byte. The hook takes that path for kicks made inside a sim pass, so jobs
// kicked from render, audio and loader threads still go to the workers. Setting the byte
// itself would change the other threads too.
//
// The FE update would then run inside AI0 every A tick: AI0 sets jm's FE-job flag through
// jm vfn 0x2C(1) (sub_82E54AC0, call at 0x8340A878). With the switch on that flag stays 0
// inside a sim pass, so the FE runs inline in the pre-pass (sub_82E56D98) as offline.
//
// NHL_DET_PASS_TIMER=1 logs the sim pass's wall time and sim-thread CPU cycles, overall and
// for passes that ran an A tick (AI0, sub_8340A670), to compare the cost with the switch on.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef __APPLE__
#include "shared/app/macos/frame_trace.h"
#include <chrono>
#else
#include <windows.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/sim_pass.h"
#include "shared/diagnostics/test_events.h"
#include "shared/gameplay/arcade_threes.h"
#include "online/client/spectating/observer.h"
#include "online/client/diagnostics/probe.h"

namespace {

constexpr uint32_t kJobManager = 0x83BF91A0;  // NhlJobManager*
constexpr uint32_t kAudioScheduler = 0x50;    // jm+0x50: slot holding the 'JobManager 4 Audio' impl pointer
constexpr uint32_t kCurrentGame = 0x83BFE998;  // u32: the current game (+0x2C sub-state, 1 = play)

bool Env(const char* name) {
  const char* v = std::getenv(name);
  return v && std::strcmp(v, "1") == 0;
}

const bool g_sync = Env("NHL_DET_SYNCJOBS");
const bool g_timer = Env("NHL_DET_PASS_TIMER");
thread_local bool t_in_pass = false;
thread_local uint32_t t_a_ticks = 0;

// Sim thread only.
uint64_t g_passes = 0, g_sync_runs = 0, g_audio_kicks = 0, g_fe_job_blocked = 0;
uint32_t g_pass_sp = 0, g_depth = 0, g_peak_depth = 0, g_peak_stack = 0;

bool SyncHere(uint8_t* base) {
  if (!g_sync || !t_in_pass) return false;
  const uint32_t game = REX_LOAD_U32(kCurrentGame);
  return game && REX_LOAD_U32(game + 0x2C) == 1;
}

}  // namespace

bool InSimPass() { return t_in_pass; }

extern "C" REX_FUNC(sub_828ADFD8) {
  t_in_pass = true;
  g_pass_sp = ctx.r1.u32;
#ifdef __APPLE__
  const auto started = g_timer ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
#else
  LARGE_INTEGER t0{}, t1{};
  ULONG64 c0 = 0, c1 = 0;
  if (g_timer) {
    QueryPerformanceCounter(&t0);
    QueryThreadCycleTime(GetCurrentThread(), &c0);
  }
#endif
  nhl::probe::SimPass(ctx, base);  // the probe's timing around __imp__sub_828ADFD8
  t_in_pass = false;
  ++g_passes;
  bool report = g_passes % 600 == 0;
  if (g_timer) {
#ifdef __APPLE__
    static double wall = 0;
    wall += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    if (report) {
      REXLOG_INFO("[det] sim pass: 600 passes, mean {:.1f} us, {} A ticks", wall / 600, t_a_ticks);
      t_a_ticks = 0;
      wall = 0;
    }
#else
    QueryPerformanceCounter(&t1);
    QueryThreadCycleTime(GetCurrentThread(), &c1);
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    // Per report window; the per-A-tick figures cover only passes that ran one.
    static double wall = 0, cycles = 0, tick_wall = 0, tick_cycles = 0;
    static uint64_t passes = 0, ticks = 0;
    const double us = double(t1.QuadPart - t0.QuadPart) * 1e6 / double(freq.QuadPart);
    ++passes;
    wall += us;
    cycles += double(c1 - c0);
    if (t_a_ticks) {
      ticks += t_a_ticks;
      tick_wall += us;
      tick_cycles += double(c1 - c0);
      t_a_ticks = 0;
    }
    report = passes >= 600 || ticks >= 120;
    if (report) {
      REXLOG_INFO("[det] sim pass: {} passes, mean {:.1f} us, {:.0f} kcycles; {} A ticks, {:.1f} us and {:.0f} "
                  "kcycles per A tick (syncjobs={})",
                  passes, wall / passes, cycles / passes / 1000, ticks, ticks ? tick_wall / ticks : 0.0,
                  ticks ? tick_cycles / ticks / 1000 : 0.0, g_sync);
      wall = cycles = tick_wall = tick_cycles = 0;
      passes = ticks = 0;
    }
#endif
  }
  if (g_sync && report)
    REXLOG_INFO("[det] syncjobs: {} passes, {} jobs run on the sim thread, {} audio kicks left to workers, "
                "{} FE job-mode requests dropped; peak nesting {}, peak guest stack {} bytes",
                g_passes, g_sync_runs, g_audio_kicks, g_fe_job_blocked, g_peak_depth, g_peak_stack);
}

extern "C" REX_FUNC(sub_826FFA00) {
  if (!SyncHere(base)) return __imp__sub_826FFA00(ctx, base);
  const uint32_t scheduler = ctx.r3.u32, job = ctx.r4.u32;
  static bool logged = false;
  if (!logged) {
    logged = true;
    const uint32_t jm = REX_LOAD_U32(kJobManager);
    REXLOG_INFO("[det] syncjobs: jm={:08X} audio impl={:08X} *(jm+0x30)={:08X}", jm,
                REX_LOAD_U32(jm + kAudioScheduler), REX_LOAD_U32(jm + 0x30));
  }
  if (scheduler == REX_LOAD_U32(REX_LOAD_U32(kJobManager) + kAudioScheduler)) {
    ++g_audio_kicks;
    return __imp__sub_826FFA00(ctx, base);
  }
  ++g_sync_runs;
  // A job's own kicks (continuations, dependents) nest here, so depth is the recursion.
  g_peak_depth = std::max(g_peak_depth, ++g_depth);
  g_peak_stack = std::max(g_peak_stack, g_pass_sp - ctx.r1.u32);
  // The game's own synchronous path (0x826FFA1C-0x826FFA38).
  sub_826FFB50(ctx, base);
  const uint32_t context = ctx.r3.u32;
  ctx.r4.u64 = job;
  sub_826FF030(ctx, base);
  ctx.r3.u64 = scheduler;
  ctx.r4.u64 = context;
  sub_826FFBA8(ctx, base);
  --g_depth;
}

// jm vfn 0x2C(on): the FE-update job flag 0x83BF91A4.
extern "C" REX_FUNC(sub_82E54AC0) {
  if (ctx.r4.u8 && SyncHere(base)) {
    ++g_fe_job_blocked;
    ctx.r4.u64 = 0;
  }
  __imp__sub_82E54AC0(ctx, base);
}

// AI0's update (A ticks only), for the per-tick cost and the tick clock's start.
extern "C" REX_FUNC(sub_8340A670) {
  OnATick();
  if (g_timer && t_in_pass) ++t_a_ticks;
  nhl::observer::SpectatorATick(base);
  // Exactly once per A tick. A host pass batches a variable number of
  // ticks, so applying a second clamp at the pass boundary breaks lockstep.
  nhl::arcade::LimitRestartMotion(ctx, base);
  __imp__sub_8340A670(ctx, base);
  OvertimeAfterATick(ctx, base);
#ifdef __APPLE__
  nhl::mac::frame_trace::live_play.store(ReadPlayState(base).live(), std::memory_order_relaxed);
#endif
  nhl::test_events::AfterATick(ctx, base);
}
