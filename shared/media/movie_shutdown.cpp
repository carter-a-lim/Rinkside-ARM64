// Closing a movie never waits for ever. The render thread closes a movie (sub_8277C168) by joining its
// decode thread, which may be asleep in sub_827BE518 until a decode job gives a picture buffer back. On the
// rig a joiner's loading movie closed as the match began with every job thread idle and that buffer never
// returned (run n3, 2026-12-21, 1 join in about 35): the picture froze, the sim crawled at 7 ticks a second
// behind the render thread and the joiner lost the server 25 s later. What loses the job is not known.
// So a decoder that starves for a second after its movie was told to close gives its input back and ends,
// and a decoder whose buffers are still out a second into its teardown is left in memory, not waited for.
//
// NHL_TEST_MOVIE_STUCK=1 (rig): every movie closed while decoding counts as starved.
#include <chrono>
#include <cstdlib>
#include <thread>
#ifdef __APPLE__
#include <rex/kernel/object/kernel_thread.h>
#endif

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

REX_EXTERN(__imp__sub_8278AFD8);
REX_EXTERN(__imp__sub_827BEC68);

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto kGiveUp = std::chrono::seconds(1);
constexpr uint32_t kClosing = 3;  // the movie player's state (+752)

void WaitForBuffer() {
#ifdef __APPLE__
  // Quitting the title can stop the workers before the movie switches to
  // kClosing. A host sleep here would keep the decoder alive indefinitely.
  rex::kernel::KernelThread::SleepFor(std::chrono::milliseconds(1));
#else
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
}

bool TestStuck() {
  static const bool on = std::getenv("NHL_TEST_MOVIE_STUCK") != nullptr;
  return on;
}
}  // namespace

// Decode one picture (r3 decoder, r8 its input chunk, r9 the movie player).
extern "C" REX_FUNC(sub_8278AFD8) {
  const uint32_t decoder = ctx.r3.u32, chunk = ctx.r8.u32, player = ctx.r9.u32;
  if (REX_LOAD_U8(decoder + 36)) {  // decodes on job threads
    const uint32_t vp6 = REX_LOAD_U32(decoder + 20);
    const uint32_t pictures = REX_LOAD_U32(vp6) + 20, references = REX_LOAD_U32(vp6 + 32) + 16;  // free counts
    auto closing = Clock::time_point::max();
    for (;;) {
      const bool close = REX_LOAD_U32(player + 752) == kClosing;
      if (int32_t(REX_LOAD_U32(pictures)) > 0 && int32_t(REX_LOAD_U32(references)) > 0 && !(close && TestStuck())) break;
      const auto now = Clock::now();
      if (close && closing == Clock::time_point::max()) closing = now;
      if (close && now - closing > kGiveUp) {
        REXLOG_WARN("[movie] closing with no buffer for the next picture (pictures {}, references {} free): decoder ended",
                    int32_t(REX_LOAD_U32(pictures)), int32_t(REX_LOAD_U32(references)));
        ctx.r3.u64 = REX_LOAD_U32(player + 456);
        ctx.r4.u64 = chunk;
        sub_8276ADB0(ctx, base);
        ctx.r3.u64 = 0;
        return;
      }
      WaitForBuffer();
    }
  }
  __imp__sub_8278AFD8(ctx, base);
}

// The decoder's teardown (r3): takes every picture buffer, then frees them all.
extern "C" REX_FUNC(sub_827BEC68) {
  const uint32_t pool = REX_LOAD_U32(ctx.r3.u32);
  const int32_t all = int32_t(REX_LOAD_U32(pool));
  // It releases the last reference (+36) itself.
  const int32_t need = REX_LOAD_U32(pool + 36) && all > 1 ? all - 1 : all;
  const auto start = Clock::now();
  while (int32_t(REX_LOAD_U32(pool + 20)) < need || TestStuck()) {
    if (Clock::now() - start > kGiveUp) {
      REXLOG_WARN("[movie] {} of {} picture buffers never came back: decoder left in memory",
                  need - int32_t(REX_LOAD_U32(pool + 20)), all);
      return;
    }
    WaitForBuffer();
  }
  __imp__sub_827BEC68(ctx, base);
}
