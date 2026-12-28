// Force-included in recompiled sources only. Both SDKs must produce the
// same bits for every lane of vlogefp and vlogefp128 in lockstep play.
#pragma once

extern "C" float nhl_det_log2f(float x);

#ifdef __APPLE__
#include <rex/ppc/fpu.h>

// The Metal SDK emits a vector estimate. Match the Windows code generator,
// which flushes denormal operands for this instruction regardless of VSCR NJ.
namespace rex::ppc::simd {
inline simde__m128 RinkSideLog2(simde__m128 input, bool /*non_java*/) noexcept {
  alignas(16) float lanes[4];
  simde_mm_store_ps(lanes, input);
  for (float& lane : lanes) lane = nhl_det_log2f(lane);
  return simde_mm_load_ps(lanes);
}
}  // namespace rex::ppc::simd

#define Log2Estimate RinkSideLog2
#else
// Include CRT declarations before mapping the Windows SDK's scalar calls.
// Host log2f can round differently on Windows and Wine.
#include <cmath>
#include <math.h>

#define log2f nhl_det_log2f
#endif
