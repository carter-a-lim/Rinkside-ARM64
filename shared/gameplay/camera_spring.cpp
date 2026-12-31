// Match cameras at high frame rates: follow the player as they do at 60 fps.
//
// sub_834396B0(out r3, follower r4, target r5, damping f1, stiffness f2) moves the point a camera looks at towards its
// target: shootouts and penalty shots, the zooming, classic, player and spectator cameras. It springs the distance
// that is left with sub_83430FB8(value*, speed*, target f1, damping f2, stiffness f3, constant speed f4, limit f5), in
// floor(frame time x 600) steps. Two things went wrong with the frame rate:
//
// 1. The speed goes in as the length of the follower's velocity, so its sign is lost: closing in reads as moving away.
//    The first step of every frame goes the wrong way and the others make up for it. At 60 fps 10 steps leave 8; at
//    120, 5 leave 3; at 200 to 300, 2 leave none and the camera stands still; at 300 to 600 the only step is the wrong
//    one and it runs away from the player. A penalty shot was seen from centre ice, or from the wrong end (issues 375,
//    653). The sign is put back here, and the stiffness scaled to the 8 steps of 10 that 60 fps has, so the
//    cameras look as they did there, at any frame rate.
// 2. The part of a step left over in a frame was dropped: the cameras were slow above 60 fps, and stood still above 600.
//    It is now one shorter step. Nothing is kept between frames.
//
// Calls from the match simulation, whose ticks are the same on every copy, are left alone.
// NHL_CAM_SPRING=0 turns both off (for comparison). Test: tools/e2e/penalty_camera_test.ps1.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <rex/hook.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/sim_pass.h"

REX_EXTERN(__imp__sub_834396B0);
REX_EXTERN(__imp__sub_83430FB8);

namespace {

constexpr uint32_t kCameraState = 0x83C9152C;    // -> the camera state: +4 the frame's length
constexpr uint32_t kFrameUnits = 0x83AD094C;     // i32: what it is multiplied by
constexpr uint32_t kLongestFrame = 0x821ED010;   // f32: the most a frame counts for
constexpr uint32_t kStepsPerUnit = 0x820178D0;   // f32
constexpr uint32_t kStep = 0x82081C74;           // f32: a step's length in seconds
constexpr uint32_t kNearTarget = 0x8201CF0C;     // f32: the constant speed's range, in frames of it

constexpr float kStepsKept = 0.8f;  // of those at 60 fps, with the first one the wrong way

thread_local bool t_closing = false;  // sub_834396B0's follower moves towards its target

bool Enabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_CAM_SPRING");
    return !(v && std::strcmp(v, "0") == 0);
  }();
  return on;
}

}  // namespace

extern "C" REX_FUNC(sub_834396B0) {
  if (!Enabled() || InSimPass()) return __imp__sub_834396B0(ctx, base);
  const uint32_t follower = ctx.r4.u32, target = ctx.r5.u32;  // follower: +0 started, +16 position, +32 velocity
  float closing = 0;
  for (uint32_t i = 0; i < 12; i += 4) {
    const auto load = [&](uint32_t at) { return std::bit_cast<float>(uint32_t(REX_LOAD_U32(at + i))); };
    closing += load(follower + 32) * (load(target) - load(follower + 16));
  }
  // The velocity is kept as (direction to the target) x (speed of the distance): negative while the distance shrinks.
  t_closing = closing < 0;
  ctx.f2.f64 = double(float(ctx.f2.f64) * kStepsKept);
  __imp__sub_834396B0(ctx, base);
  t_closing = false;  // it was there already: no spring
}

extern "C" REX_FUNC(sub_83430FB8) {
  const uint32_t state = REX_LOAD_U32(kCameraState);
  if (!Enabled() || !state || InSimPass()) return __imp__sub_83430FB8(ctx, base);
  const auto load = [&](uint32_t at) { return std::bit_cast<float>(uint32_t(REX_LOAD_U32(at))); };
  const uint32_t value_at = ctx.r3.u32, speed_at = ctx.r4.u32;
  const float target = float(ctx.f1.f64), damping = float(ctx.f2.f64), stiffness = float(ctx.f3.f64), constant = float(ctx.f4.f64),
              limit = float(ctx.f5.f64), frame = load(state + 4);
  if (std::exchange(t_closing, false)) REX_STORE_U32(speed_at, std::bit_cast<uint32_t>(-load(speed_at)));
  const float before = load(speed_at);
  // The game's own test: close to the target it goes there at a constant speed, by the frame's length already.
  const bool steady = before != 0.f && std::fabs(before) < constant && std::fabs(target - load(value_at)) < frame * constant * load(kNearTarget);
  __imp__sub_83430FB8(ctx, base);
  if (steady) return;
  const float steps = std::min(frame * float(int32_t(REX_LOAD_U32(kFrameUnits))), load(kLongestFrame)) * load(kStepsPerUnit);
  const float rest = (steps - std::floor(steps)) * load(kStep);
  if (!(rest > 0.f)) return;
  const float offset = load(value_at) - target, speed = load(speed_at);
  const float force = offset * stiffness + speed * damping;
  REX_STORE_U32(value_at, std::bit_cast<uint32_t>(offset + speed * rest + target));
  REX_STORE_U32(speed_at, std::bit_cast<uint32_t>(std::clamp(speed - force * rest, -limit, limit)));
}
