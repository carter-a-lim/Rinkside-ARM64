// Native Metal counterpart of shared/performance/frame_pacing.cpp.
#include <chrono>
#include <cstdlib>
#include <pthread/qos.h>
#include <thread>

#include "generated/default/nhllegacy_init.h"
#include <rex/hook.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/logging.h>
#include "shared/app/macos/frame_trace.h"
#include "shared/input/menu_kbm.h"
#include "shared/app/macos/netplay.h"

namespace {
// A simulation tick can be the last one before pausing. The presentation
// interval keeps updating in pause menus and during faceoffs, as on PC.
std::atomic<bool> match_keys_active{false};
int RenderCap() {
  static const int cap = [] {
    const char* option = std::getenv("RINKSIDE_FPS_CAP");
    // Only Direct Play runs the swap-driven lockstep clock.
    const char* direct = std::getenv("NHL_NETPLAY");
    if (!option || (direct && *direct)) return 0;
    const long fps = std::strtol(option, nullptr, 10);
    return fps == -1 || (fps >= 30 && fps <= 240) ? int(fps) : 0;
  }();
  return cap;
}
}  // namespace

// As on PC, Uncapped leaves gameplay alone and limits menus to about 143 fps
// (7 ticks of the fast 1000 Hz guest clock). Preserve all other descriptor bits.
REX_EXTERN(__imp__sub_827F0D88);
REX_HOOK_RAW(sub_827F0D88) {
  constexpr uint32_t kIntervalMask = 0xF00;
  const uint32_t descriptor = ctx.r3.u32;
  match_keys_active.store((descriptor & kIntervalMask) == 0x100, std::memory_order_relaxed);
  if (RenderCap() == -1 && ((descriptor & kIntervalMask) >> 8) > 1) {
    ctx.r3.u64 = (descriptor & ~kIntervalMask) | (7u << 8);
  }
  __imp__sub_827F0D88(ctx, base);
}

// Pace on the game thread at the same D3D Swap as the PC client. Waiting
// inside VdSwap instead blocks the GPU worker and can make audio stutter.
REX_EXTERN(__imp__sub_827F0F38);
REX_HOOK_RAW(sub_827F0F38) {
  using Clock = std::chrono::steady_clock;
  static const auto period = [] {
    // Metal can present twice as fast as the Direct Play guest clock.
    // Pace the game thread without changing the time exchanged with peers.
    if (const auto intervals = nhl::netplay::FrameVBlanks()) {
      REXLOG_INFO("[macOS] Direct Play pacing: {} refreshes per swap at 60 Hz", intervals);
      return std::chrono::nanoseconds(1'000'000'000LL * intervals / 60);
    }
    const int fps = RenderCap();
    if (fps <= 0)
      return std::chrono::nanoseconds::zero();
    REXLOG_INFO("[macOS] Render frame cap {} fps", fps);
    return std::chrono::nanoseconds(1'000'000'000 / fps);
  }();
  const bool trace = nhl::mac::frame_trace::Enabled();
  const auto ready = trace ? Clock::now() : Clock::time_point{};
  if (period.count()) {
    // Only the capped render thread needs precise wakeups. Raising its
    // priority without the limiter can delay other work on busy frames.
    [[maybe_unused]] thread_local const int qos =
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    thread_local Clock::time_point slot{};
    const auto now = Clock::now();
    if (now - slot > period) {
      slot = now;
    } else {
      slot += period;
      // macOS can coalesce long sleeps by a fraction of their duration.
      // Leave a short final sleep to reduce late frames without spinning.
      const auto remaining = slot - now;
      if (remaining > std::chrono::milliseconds(2)) {
        std::this_thread::sleep_until(slot - remaining / 8);
      }
      std::this_thread::sleep_until(slot);
    }
  }
  const auto begin = trace ? Clock::now() : Clock::time_point{};
  __imp__sub_827F0F38(ctx, base);
  if (trace) {
    const auto end = Clock::now();
    thread_local Clock::time_point last{};
    thread_local unsigned frame = 0;
    ++frame;
    const auto us = [](auto duration) {
      return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
    };
    if (last != Clock::time_point{}) {
      REXLOG_INFO("MacFrame {} live={} prep={} limit={} swap={} total={}", frame,
                  int(nhl::mac::frame_trace::live_play.load(std::memory_order_relaxed)),
                  us(ready - last), us(begin - ready), us(end - begin), us(end - last));
    }
    last = end;
  }
}

// As on PC, give the GPU worker a chance to catch up when D3D polls a
// pending fence. The guest's delay instructions compile away on this host.
// Preserve the original status and never delay a successful check.
REX_EXTERN(__imp__sub_827E2BC8);
REX_HOOK_RAW(sub_827E2BC8) {
  __imp__sub_827E2BC8(ctx, base);
  using Clock = std::chrono::steady_clock;
  thread_local Clock::time_point waiting_since{};
  if (!ctx.r3.u32) {
    waiting_since = {};
    return;
  }
  // During shutdown the GPU may stop advancing the fence. Let the SDK
  // unwind this guest thread here instead of forcing an asynchronous
  // stop inside the recompiled swap loop after the shutdown timeout.
  rex::kernel::KernelThread::CheckStop();
  static const bool sleep_on = [] {
    const char* value = std::getenv("NHL_GPU_POLL_SLEEP");
    return !value || *value != '0';
  }();
  if (!sleep_on) return;

  const auto now = Clock::now();
  if (waiting_since == Clock::time_point{}) waiting_since = now;
  if (now - waiting_since >= std::chrono::microseconds(50)) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
}

// The guest bus effect runs on the mixer thread, upstream of the SDL
// playback callback. Give it the same scheduling priority as Metal so
// it can replenish the queue during replays without adding audio latency.
REX_EXTERN(__imp__sub_825C1238);
REX_HOOK_RAW(sub_825C1238) {
  [[maybe_unused]] thread_local const int qos =
      pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  __imp__sub_825C1238(ctx, base);
}

// The render thread can also poll a guest job whose producer has exited.
// Check at the loop boundary, without changing the guest clock or result.
REX_EXTERN(__imp__sub_826FE828);
REX_HOOK_RAW(sub_826FE828) {
  if (rex::kernel::KernelThread::IsStopPending()) {
    rex::kernel::KernelThread::CheckStop();
  }
  __imp__sub_826FE828(ctx, base);
}

namespace nhl::menu_kbm {
bool MatchKeysActive() { return match_keys_active.load(std::memory_order_relaxed) && !ControllerSettings(); }
}

namespace nhl::frame_pacing {
bool InGameplay() {
  return nhl::mac::frame_trace::live_play.load(std::memory_order_relaxed);
}
}
