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
#include <chrono>
#include <cstdint>
#include <thread>
#ifdef __APPLE__
#include <rex/kernel/object/kernel_thread.h>
#endif

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

REX_EXTERN(__imp__sub_82E56CB8);

namespace {

// WaitOn polls this callback on every iteration once the wait is past its limit: ARMN-321's
// hog run (2026-12-31) called it ~3 million times a second, and the old one-line-per-100-calls
// rule wrote ~100 MB in 18 s and rotated the run log away. Log the first few calls, then at
// most one line every 5 s, and one summary line when the callbacks stop (the job finished or
// the wait gave up; the game exits through TerminateProcess, so there is no exit hook to use).
constexpr uint32_t kLogFirst = 5;
constexpr auto kLogEvery = std::chrono::seconds(5);
constexpr auto kEpisodeGap = std::chrono::seconds(2);

std::atomic<uint32_t> g_calls{0};
std::atomic<uint32_t> g_logged{0};
std::atomic<int64_t> g_last_log_ns{0};
std::atomic<bool> g_watching{false};

void WatchEpisodeEnd() {
  if (g_watching.exchange(true)) return;
  std::thread([] {
    using Clock = std::chrono::steady_clock;
    uint32_t last = g_calls.load(std::memory_order_relaxed);
    auto last_change = Clock::now();
    const auto start = last_change;
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      const uint32_t calls = g_calls.load(std::memory_order_relaxed);
      if (calls != last) {
        last = calls;
        last_change = Clock::now();
      } else if (Clock::now() - last_change >= kEpisodeGap) {
        break;
      }
    }
    const uint32_t calls = g_calls.load(std::memory_order_relaxed);
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    REXLOG_WARN("[jobs] job-wait timeouts stopped: {} callbacks in {:.1f} s, {} lines logged", calls, seconds,
                g_logged.load(std::memory_order_relaxed));
    g_calls.store(0, std::memory_order_relaxed);
    g_logged.store(0, std::memory_order_relaxed);
    g_last_log_ns.store(0, std::memory_order_relaxed);
    g_watching.store(false, std::memory_order_relaxed);
  }).detach();
}

}  // namespace

extern "C" REX_FUNC(sub_82E56CB8) {
  using Clock = std::chrono::steady_clock;
  const uint32_t n = g_calls.fetch_add(1, std::memory_order_relaxed) + 1;
  const int64_t now_ns = Clock::now().time_since_epoch().count();
  const int64_t prev_ns = g_last_log_ns.load(std::memory_order_relaxed);
  const bool due = n <= kLogFirst || prev_ns == 0 ||
                   now_ns - prev_ns >= std::chrono::duration_cast<Clock::duration>(kLogEvery).count();
  if (due) {
    g_last_log_ns.store(now_ns, std::memory_order_relaxed);
    g_logged.fetch_add(1, std::memory_order_relaxed);
    if (n <= kLogFirst) {
      REXLOG_WARN("[jobs] a job wait passed the scheduler's time limit ({} so far): waiting on, no report", n);
    } else {
      REXLOG_WARN("[jobs] a job wait still over its time limit: {} callbacks so far (logging at most every {} s)", n,
                  std::chrono::duration_cast<std::chrono::seconds>(kLogEvery).count());
    }
  }
  WatchEpisodeEnd();
#ifdef __APPLE__
  // WaitOn polls this callback on every iteration after the deadline; yield instead of spinning.
  rex::kernel::KernelThread::SleepFor(std::chrono::milliseconds(1));
#endif
  ctx.r3.u64 = 1;
}
