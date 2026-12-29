// Guest frame-rate cap (fps_cap setting / NHL_FPS_CAP=<fps|-1>).
//
// The game caps itself through the 360 D3D presentation interval, not a timer
// of its own: D3D Swap (sub_827F0F38) packs the device's PRESENTINTERVAL render
// state (device+14000) into bits 8-11 of a swap descriptor and queues
// sub_827F0D88 to run when the GPU reaches the swap. That function computes the
// vblank the flip may happen on (last flip vblank + interval) and queues the
// flip; the vblank interrupt (sub_827F0C58) performs it and wakes the waiting
// Present. NHL Legacy uses interval 2 in menus (30 fps at the 60 Hz guest
// vblank) and 1 in gameplay.
//
// A cap (and Console, 0) is a frame limiter: the guest vblank runs as when
// uncapped (1000 Hz, interval 1, an early vblank once a flip is queued) and the
// game thread waits in D3D Swap (sub_827F0F38) until the frame's slot (last
// slot + 1/cap; Console: the game's interval / 60 s, so 60 fps in play and 30
// in menus). Waiting on the GPU thread instead let the game thread run frames
// ahead in bursts: cutscenes played at half speed with stuttering audio. A late frame is shown as soon as it is ready. Capping by the vblank
// instead (a vblank at a multiple of the cap) made a frame 1 ms late wait for
// the next vblank: at 60 fps a 17 ms frame became 33 ms, a 3060 Ti at 1440p
// near 16.7 ms a frame dropped to 45 fps (a player's log, 2026-12-09).
// NHL_FRAME_LIMITER=0 restores the vblank cap (Console: the game's own pacing).
// Uncapped = interval 1 at a 1000 Hz vblank, no wait.
//
// Simulation speed does not follow the frame rate: the game times play from
// the guest clock. Checked with CPU-vs-CPU Play Now games: the game clock ran
// 6.0 game-s per real second at the stock cap and with a 120 fps cap while the
// frame rate moved between 65 and 99 fps.
//

#include "shared/performance/frame_pacing.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define NHL_CPU_PAUSE() _mm_pause()
#elif defined(_M_ARM64) || defined(__aarch64__)
#include <intrin.h>
// The ARM64 pause hint (yield) in the spin loops. NHL_CPU_PAUSE_HINT=0 turns it
// back into the old no-op, so one build can A/B the hint against itself.
bool CpuPauseHintOn() {
  static const bool on = [] {
    const char* e = std::getenv("NHL_CPU_PAUSE_HINT");
    return !(e && *e == '0');
  }();
  return on;
}
#define NHL_CPU_PAUSE() do { if (CpuPauseHintOn()) __yield(); } while (0)
#else
#define NHL_CPU_PAUSE() ((void)0)
#endif

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/netplay.h"

#include <rex/cvar.h>
#include <rex/graphics/graphics_system.h>
#include <rex/hook.h>
#include <rex/logging.h>

REXCVAR_DECLARE(int32_t, guest_vblank_rate);
REXCVAR_DECLARE(bool, vsync);

namespace {

constexpr uint32_t kIntervalShift = 8;
constexpr uint32_t kIntervalMask = 0xFu << kIntervalShift;
constexpr int32_t kVblanksPerFrame = 2;
constexpr int32_t kMaxVblankRate = 1000;

// -1 = leave the guest's interval alone.
int32_t g_interval = -1;

// Uncapped: fire a guest vblank as soon as a flip is queued. The GPU waits for
// the previous flip before it renders the next frame (a WAIT_REG_MEM on the
// flip flag that the vblank interrupt clears), so with 1000 Hz vblanks every
// frame stalled the command processor for 0.5 ms on average, up to 1.9 ms:
// measured 150-180 ms per second of its time. NHL_EARLY_VBLANK=0 disables.
bool g_early_vblank = false;

// Uncapped menus: the game asks for interval 2 (30 fps) in menus, and Uncapped
// turned that into 220-550 fps of menu frames nobody can see, a full core or
// more of render work. There Uncapped waits 7 of the 1000 Hz vblanks per frame
// instead (~143 fps). Gameplay (interval 1) stays uncapped.
// NHL_MENU_UNCAPPED=1 restores the old behavior.
constexpr uint32_t kUncappedMenuInterval = 7;
bool g_uncapped_menus_capped = false;

// The interval the game asked for in its last swap (0 before the first).
std::atomic<uint32_t> g_guest_interval{0};

// Frame limiter (see the top): > 0 = frames per second; kConsoleCap = the
// game's interval at 60 Hz; 0 = off.
constexpr int32_t kConsoleCap = -60;
int32_t g_limit = 0;

// Waits until `until`: sleeps on a high-resolution timer while more than
// kLimitSpin is left (Windows 10 1803+; wine/Proton have it too, else Sleep(1)),
// then spins, so the flip lands within tens of microseconds of its slot.
constexpr auto kLimitSpin = std::chrono::microseconds(1500);
void WaitUntil(std::chrono::steady_clock::time_point until) {
  thread_local HANDLE timer = CreateWaitableTimerExW(
      nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  for (;;) {
    const auto left = until - std::chrono::steady_clock::now();
    if (left <= std::chrono::nanoseconds::zero()) return;
    if (left > kLimitSpin) {
      const auto sleep = left - kLimitSpin;
      LARGE_INTEGER due;
      due.QuadPart = -std::max<LONGLONG>(
          1, std::chrono::duration_cast<std::chrono::nanoseconds>(sleep).count() / 100);
      if (!(timer && SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0) &&
            WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0)) {
        Sleep(1);
      }
      continue;
    }
    NHL_CPU_PAUSE();
  }
}

// Holds the swap until the frame's slot. A frame on time keeps the slots even
// (the next slot is this one + period, so the average is the cap exactly); a
// frame later than a whole period starts the slots again from now (no burst of
// catch-up frames after a hitch).
void LimitFrame(uint32_t asked) {
  using clock = std::chrono::steady_clock;
  static clock::time_point slot{};
  const auto period = g_limit == kConsoleCap
                          ? std::chrono::nanoseconds(1'000'000'000LL * (asked ? asked : 1) / 60)
                          : std::chrono::nanoseconds(1'000'000'000LL / g_limit);
  const auto now = clock::now();
  if (slot == clock::time_point{} || now - slot > period) {
    slot = now;  // first frame, or late by more than a frame: show it now
    return;
  }
  slot += period;
  WaitUntil(slot);
}

}  // namespace

namespace nhl::frame_pacing {

void Configure(int32_t fps_cap) {
#if defined(_M_ARM64) || defined(__aarch64__)
  REXLOG_INFO("[frame-pacing] arm64 cpu pause hint: {}", CpuPauseHintOn() ? "on (yield)" : "off");
#endif
  if (const char* e = std::getenv("NHL_FPS_CAP"); e && *e) {
    fps_cap = int32_t(std::strtol(e, nullptr, 10));
  }
  // Lockstep advances virtual time once per VdSwap, not per simulation tick.
  // Extra swaps would advance both peers' simulation clocks too quickly.
  if (nhl::netplay::Active()) {
    if (fps_cap != 0) {
      REXLOG_WARN("[frame-pacing] ignoring cap {} in lockstep netplay; "
                  "virtual time advances at each swap", fps_cap);
    }
    return;
  }
  const char* lim = std::getenv("NHL_FRAME_LIMITER");
  const bool limiter = !(lim && *lim == '0');
  if (fps_cap == 0 && !limiter) return;
  int32_t vblank_rate = kMaxVblankRate;
  g_interval = 1;
  if (limiter && fps_cap >= 0) {
    if (fps_cap > kMaxVblankRate) fps_cap = kMaxVblankRate;
    g_limit = fps_cap == 0 ? kConsoleCap : fps_cap;
    const char* e = std::getenv("NHL_EARLY_VBLANK");
    g_early_vblank = !(e && *e == '0');
  } else if (fps_cap > 0) {
    if (fps_cap > kMaxVblankRate) fps_cap = kMaxVblankRate;
    if (fps_cap * kVblanksPerFrame <= kMaxVblankRate) {
      g_interval = kVblanksPerFrame;
    }
    vblank_rate = fps_cap * g_interval;
    if (vblank_rate > kMaxVblankRate) vblank_rate = kMaxVblankRate;
  }
  // Uncapped must also bypass the host presenter's refresh-rate limit. This
  // runs after persisted V-Sync is loaded and leaves the saved choice intact.
  if (fps_cap < 0) REXCVAR_SET(vsync, false);
  if (fps_cap < 0) {
    const char* e = std::getenv("NHL_EARLY_VBLANK");
    g_early_vblank = !(e && *e == '0');
    const char* m = std::getenv("NHL_MENU_UNCAPPED");
    g_uncapped_menus_capped = !(m && *m == '1');
  }
  REXCVAR_SET(guest_vblank_rate, vblank_rate);
  REXLOG_INFO("[frame-pacing] cap {} -> guest vblank {} Hz, present interval {}{}",
              fps_cap < 0 ? "uncapped" : fps_cap == 0 ? std::string("console") : std::to_string(fps_cap),
              vblank_rate, g_interval, g_limit ? ", frame limiter" : "");
}

void BeforeSwap() {
  if (g_limit) LimitFrame(g_guest_interval.load(std::memory_order_relaxed));
}

bool InGameplay() { return g_guest_interval.load(std::memory_order_relaxed) == 1; }

}  // namespace nhl::frame_pacing

// NHL_PRESENT_INTERVAL_PIN=1: keep the interval the renderer was configured with for every swap,
// so the game's 1 -> 2 switch at a goal celebration never reaches the flip (device-lost bisect).
bool PinPresentInterval() {
  static const bool on = [] {
    const char* e = std::getenv("NHL_PRESENT_INTERVAL_PIN");
    return e && *e == '1';
  }();
  return on;
}

// Swap queue (r3 = swap descriptor; interval in bits 8-11).
REX_HOOK_RAW(sub_827F0D88) {
  const uint32_t asked = (ctx.r3.u32 & kIntervalMask) >> kIntervalShift;
  if (g_guest_interval.exchange(asked, std::memory_order_relaxed) != asked)
    REXLOG_INFO("[frame-pacing] game present interval {}", asked);
  const bool capped_menu = g_uncapped_menus_capped && asked > 1 && !PinPresentInterval();
  if (g_interval >= 0) {
    const uint32_t interval = capped_menu ? kUncappedMenuInterval : uint32_t(g_interval);
    const uint32_t desc = ctx.r3.u32;
    ctx.r3.u64 = (desc & ~kIntervalMask) | (interval << kIntervalShift);
  }
  __imp__sub_827F0D88(ctx, base);
  // An early vblank would flip a capped menu frame at once.
  if (g_early_vblank && !capped_menu) rex::graphics::RequestEarlyGuestVblank();
}

// D3D's GPU wait poll (sub_827E2BC8: returns r3=1 while the GPU hasn't caught
// up). On the console it delays ~512 cycles (4 x 8 db16cyc) before reading the
// GPU's read pointer; db16cyc compiles to nothing, so the render thread polled
// in a tight loop. Pauses between polls (~the console's delay) still left the
// guest render thread at 97% of a core at a 60 fps cap (2026-11-06 profile):
// it waits for the GPU, which waits for the vblank, for most of each frame.
// So a wait spins with pauses for its first 50 us (short waits stay exact),
// then sleeps 100 us between polls on a high-resolution timer.
// NHL_GPU_POLL_SLEEP=0 keeps the pause-only spin.
namespace {
constexpr auto kPollSpin = std::chrono::microseconds(50);
constexpr LONGLONG kPollSleep = -1000;  // 100 us, relative, in 100 ns units

bool PollSleepOn() {
  static const bool on = [] {
    const char* e = std::getenv("NHL_GPU_POLL_SLEEP");
    return !(e && *e == '0');
  }();
  return on;
}

// Waits kPollSleep on a per-thread high-resolution timer (Windows 10 1803+).
bool PollSleep() {
  thread_local HANDLE timer = CreateWaitableTimerExW(
      nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  LARGE_INTEGER due;
  due.QuadPart = kPollSleep;
  return timer && SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0) &&
         WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0;
}
}  // namespace

namespace {

// Guest GPU read-pointer poll statistics for the slow-frame probe: entered
// count, time inside, and the longest single entry, since the last reset.
std::atomic<uint64_t> g_guest_wait_calls{0};
std::atomic<uint64_t> g_guest_wait_us{0};
std::atomic<uint64_t> g_guest_wait_max_us{0};

struct GuestWaitTick {
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  ~GuestWaitTick() {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    g_guest_wait_calls.fetch_add(1, std::memory_order_relaxed);
    g_guest_wait_us.fetch_add(uint64_t(us), std::memory_order_relaxed);
    uint64_t prev = g_guest_wait_max_us.load(std::memory_order_relaxed);
    while (uint64_t(us) > prev &&
           !g_guest_wait_max_us.compare_exchange_weak(prev, uint64_t(us),
                                                      std::memory_order_relaxed)) {
    }
  }
};

}  // namespace

namespace nhl::frame_pacing {

GuestWaitStats TakeGuestWaitStats() {
  GuestWaitStats s;
  s.calls = g_guest_wait_calls.exchange(0, std::memory_order_relaxed);
  s.total_ms = double(g_guest_wait_us.exchange(0, std::memory_order_relaxed)) / 1000.0;
  s.max_ms = double(g_guest_wait_max_us.exchange(0, std::memory_order_relaxed)) / 1000.0;
  return s;
}

}  // namespace nhl::frame_pacing

REX_HOOK_RAW(sub_827E2BC8) {
  __imp__sub_827E2BC8(ctx, base);
  GuestWaitTick tick;  // two clock reads per poll: measured as noise-free in the poll loop
  thread_local bool waiting = false;
  thread_local std::chrono::steady_clock::time_point wait_start;
  if (ctx.r3.u32 == 0) {
    waiting = false;
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (!waiting) {
    waiting = true;
    wait_start = now;
  }
  if (PollSleepOn() && now - wait_start >= kPollSpin && PollSleep()) return;
  for (int i = 0; i < 8; ++i) NHL_CPU_PAUSE();
}
