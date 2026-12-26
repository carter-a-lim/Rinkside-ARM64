// The job scheduler's watchdog (EA::Jobs WaitOn, sub_826FE828): a wait that runs longer than its
// limit calls the callback at *0x83D945E0, the game's "Job Scheduler has timed out" report
// (sub_82E56CB8 -> sub_82E56838: registers and every job thread's call stack as HTML). The report
// walks each job thread's guest stack by its back chain (sub_825FADB8), which on the recompiled
// game runs off the end of the stack: the host faults (rig run 64, 2026-11-12: a spectator
// fast-forwarding a 3 on 3 match at x8, three copies and another game on one PC, crashed 2 s
// into its catch-up; stack AI1 sub_8340AA80 -> WaitOn sub_826FD840 -> sub_826FE828 -> report).
// The report also answers 0, which makes the wait give up on a job still running.
// Here the callback logs and answers 1: the wait goes on, as when no callback is registered.
// A slow PC waits longer for its jobs; nothing is abandoned and nothing crashes.

#include <atomic>
#ifdef __APPLE__
#include <chrono>
#include <rex/kernel/object/kernel_thread.h>
#endif

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

REX_EXTERN(__imp__sub_82E56CB8);

extern "C" REX_FUNC(sub_82E56CB8) {
#ifdef __APPLE__
  // WaitOn polls this callback on every iteration after the deadline.
  // Keep checking completion without spinning or flooding the session log.
  using Clock = std::chrono::steady_clock;
  static thread_local Clock::time_point next_report{};
  const auto now = Clock::now();
  if (now >= next_report) {
    REXLOG_WARN("[jobs] a job wait passed the scheduler's time limit, still waiting");
    next_report = now + std::chrono::seconds(5);
  }
  rex::kernel::KernelThread::SleepFor(std::chrono::milliseconds(1));
#else
  static std::atomic<uint32_t> count{0};
  const uint32_t n = count.fetch_add(1) + 1;
  if (n <= 5 || n % 100 == 0)
    REXLOG_WARN("[jobs] a job wait passed the scheduler's time limit ({} so far): waiting on, no report", n);
#endif
  ctx.r3.u64 = 1;
}
