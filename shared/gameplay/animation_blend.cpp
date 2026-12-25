#include <atomic>
#include <cstdint>
#include <cstdlib>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

namespace {
// sub_82C7E2E0 loads descriptor+12 into r7, saves it at sp+88, then
// calls the destination lookup. Capture the actual loaded registers here
// without walking the command stream a second time. Diagnostics only.
struct BlendInput {
  const PPCContext* context;
  uint32_t stack, descriptor, count, source_slot;
};
thread_local BlendInput input{};
}  // namespace

REX_EXTERN(__imp__sub_83230628);
extern "C" REX_FUNC(sub_83230628) {
  if (uint32_t(ctx.lr) == 0x82C7E36C)
    input = {&ctx, ctx.r1.u32, ctx.r11.u32, ctx.r7.u32, ctx.r14.u32};
  __imp__sub_83230628(ctx, base);
}

// The first pass consumes three mask bytes per transform (832278D0).
// The next pass starts there and processes last + 1 - 3 * count channels
// (8321F358). Reject a bad blend before either pass can modify a pose.
REX_EXTERN(__imp__sub_83227D00);
extern "C" REX_FUNC(sub_83227D00) {
  const auto mask_length = [&](uint32_t pose) -> uint32_t {
    if (!pose) return 0;
    const auto offset = REX_LOAD_U16(pose + 28);
    return offset ? REX_LOAD_U32(pose + offset) : 0;
  };
  const uint32_t count = ctx.r7.u32;
  const uint64_t required = uint64_t(count) * 3;
  const uint64_t channels = ctx.r9.u32 ? uint64_t(REX_LOAD_U32(ctx.r9.u32 + 4)) + 1 : 0;
  const uint32_t destination = mask_length(ctx.r3.u32);
  const uint32_t source = mask_length(ctx.r4.u32);
  const bool invalid = !channels || !destination || !source || required > channels ||
                       required > destination || required > source;
  const bool matched = uint32_t(ctx.lr) == 0x82C7EADC && input.context == &ctx && input.stack == ctx.r1.u32;
  static const bool trace = std::getenv("NHL_ANIM_BLEND_TRACE") != nullptr;
  if (invalid || (matched && input.count != count) || trace) {
    static std::atomic<unsigned> rejected{0}, sampled{0};
    const bool anomaly = invalid || (matched && input.count != count);
    auto& counter = anomaly ? rejected : sampled;
    if (counter.fetch_add(1, std::memory_order_relaxed) < 4) {
      REXLOG_WARN("[animation] {} from {:08X} matched={} descriptor={:08X} loaded={:08X} count={:08X} "
                  "slot={} poses={:08X}/{:08X} channels={} masks={}/{}",
                  invalid ? "Skipped invalid animation blend" : anomaly ? "Changed blend count" : "Blend sample",
                  uint32_t(ctx.lr), matched, matched ? input.descriptor : 0, matched ? input.count : 0,
                  count, matched ? input.source_slot : 0, ctx.r3.u32, ctx.r4.u32, channels, destination, source);
    }
  }
  input = {};
  if (!invalid) __imp__sub_83227D00(ctx, base);
}

// 83243598 pushes 20-byte scopes at +60 and appends their child words
// to the vector at +76. A stray end command must not pop an empty stack
// or give 8321AC88 a count that runs past the last child.
REX_EXTERN(__imp__sub_83243650);
extern "C" REX_FUNC(sub_83243650) {
  const uint32_t reader = ctx.r3.u32;
  const uint32_t begin = REX_LOAD_U32(reader + 60);
  const uint32_t end = REX_LOAD_U32(reader + 64);
  const uint32_t words = REX_LOAD_U32(reader + 76);
  const uint32_t tail = REX_LOAD_U32(reader + 80);
  const bool scope = begin && end > begin && end <= REX_LOAD_U32(reader + 68) &&
                     (end - begin) % 20 == 0;
  const uint32_t first = scope ? REX_LOAD_U32(end - 16) : 0;
  const uint32_t count = scope ? REX_LOAD_U32(end - 12) : 0;
  if (scope && tail >= words && tail <= REX_LOAD_U32(reader + 84) &&
      (words || !tail) && uint64_t(first) + count <= (tail - words) / 4) {
    __imp__sub_83243650(ctx, base);
    return;
  }
  static std::atomic<unsigned> rejected{0};
  if (rejected.fetch_add(1, std::memory_order_relaxed) < 4)
    REXLOG_WARN("[animation] Invalid scope at {:08X} stack={:08X}/{:08X} words={:08X}/{:08X} first={} count={}",
                reader, begin, end, words, tail, first, count);
}
