// Guest import overrides for lockstep netplay (see online/client/netplay/netplay.h). Vulkan build
// only, alongside shared/input/input_block.cpp, which routes XamInputGetState.
//
//   __imp__VdSwap                  frame boundary -> netplay::OnFrame, then the
//                                  SDK swap (exported from rexruntime.dll).
//   __imp__XamInputGetCapabilities report exactly pads 0 and 1 connected on both
//                                  machines, independent of local hardware.
//   __imp__XamInputGetKeystrokeEx  silenced: keystrokes come from local hardware
//                                  outside the lockstep stream and would desync.
//
// Every override is a straight pass-through to the SDK behavior when netplay is
// off (NHL_NETPLAY unset); capabilities are reused for a few ms.

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

#include "generated/default/nhllegacy_init.h"

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/input/input.h>
#ifdef __APPLE__
#include "online/client/netplay/netplay.h"
#include "shared/app/macos/netplay_imports.inc"
#include "online/client/diagnostics/probe.h"
#else
#include <rex/input/input_system.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xtypes.h>
#include <rex/types.h>

#include "shared/diagnostics/dev_pad.h"
#include "shared/input/menu_kbm.h"
#include "online/client/netplay/netplay.h"
#include "shared/input/pad_tuning.h"
#include "online/client/diagnostics/probe.h"

// SDK entries we chain to. Not declared in SDK headers; rexruntime exports all
// symbols (WINDOWS_EXPORT_ALL_SYMBOLS). Signatures must match the SDK sources:
// src/kernel/xboxkrnl/xboxkrnl_video.cpp, src/kernel/xam/xam_input.cpp.
namespace rex::kernel::xboxkrnl {
void VdSwap_entry(mapped_void buffer_ptr, mapped_void fetch_ptr, mapped_void unk2,
                  mapped_void unk3, mapped_void unk4, mapped_u32 frontbuffer_ptr,
                  mapped_u32 texture_format_ptr, mapped_u32 color_space_ptr, mapped_u32 width,
                  mapped_u32 height);
}  // namespace rex::kernel::xboxkrnl
namespace rex::kernel::xam {
u32 XamInputGetCapabilities_entry(u32 user_index, u32 flags,
                                  ppc_ptr_t<rex::input::X_INPUT_CAPABILITIES> caps);
u32 XamInputGetKeystrokeEx_entry(mapped_u32 user_index_ptr, u32 flags,
                                 ppc_ptr_t<rex::input::X_INPUT_KEYSTROKE> keystroke);
}  // namespace rex::kernel::xam
// shared/input/input_block.cpp: how long a pad poll's answer is reused (QPC ticks).
namespace nhl::input_poll {
int64_t ReuseTicks();
int64_t Now();
}  // namespace nhl::input_poll

namespace {

using rex::X_RESULT;  // the X_ERROR_* macros expand to an unqualified cast

constexpr uint32_t kXInputFlagGamepad = 0x01;
constexpr uint32_t kXInputFlagAnyUser = 1u << 30;
constexpr uint32_t kXInputDevTypeGamepad = 0x01;
constexpr uint32_t kXInputDevSubTypeGamepad = 0x01;

// Guest input manager (r3 of sub_828972A8), captured from the game's input
// thread. 0 until seen.
std::atomic<uint32_t> g_input_manager{0};

// Reuses an answer for a few ms, like XamInputGetState (shared/input/input_block.cpp
// explains why). Per thread, keyed by the call's arguments.
struct CachedCaps {
  int64_t at = 0;
  uint32_t user_index = 0, flags = 0, result = 0;
  rex::input::X_INPUT_CAPABILITIES caps{};
};
thread_local CachedCaps t_caps[4];

void FullGamepad(ppc_ptr_t<rex::input::X_INPUT_CAPABILITIES> caps);

u32 SystemGetCapabilities(u32 user_index, u32 flags,
                          ppc_ptr_t<rex::input::X_INPUT_CAPABILITIES> caps) {
  const uint32_t slot = uint32_t(user_index) & 3;
  if (!caps || !nhl::input_poll::ReuseTicks()) {
    return rex::kernel::xam::XamInputGetCapabilities_entry(user_index, flags, caps);
  }
  CachedCaps& c = t_caps[slot];
  const int64_t now = nhl::input_poll::Now();
  if (!c.at || now - c.at >= nhl::input_poll::ReuseTicks() || c.user_index != user_index ||
      c.flags != flags) {
    c.result = rex::kernel::xam::XamInputGetCapabilities_entry(user_index, flags, caps);
    if (c.result == X_ERROR_SUCCESS) {
      const rex::input::X_INPUT_CAPABILITIES* src = caps;
      std::memcpy(&c.caps, src, sizeof(c.caps));
    }
    c.at = now;
    c.user_index = user_index;
    c.flags = flags;
    return c.result;
  }
  if (c.result == X_ERROR_SUCCESS) {
    rex::input::X_INPUT_CAPABILITIES* dst = caps;
    std::memcpy(dst, &c.caps, sizeof(*dst));
  }
  return c.result;
}

u32 NhlXamInputGetCapabilities(u32 user_index, u32 flags,
                               ppc_ptr_t<rex::input::X_INPUT_CAPABILITIES> caps) {
  if (!nhl::netplay::Active() || !caps) {
    // "Ignore extra controllers" (shared/input/pad_tuning.h): pads 2-4 read as unplugged.
    const bool any = (user_index & 0xFF) == 0xFF || (flags & kXInputFlagAnyUser);
    if (!any && (user_index & 0xFF) != 0 && nhl::pad_tuning::IgnoreExtraPads()) return X_ERROR_DEVICE_NOT_CONNECTED;
    if (!any && caps && nhl::dev_pad::Connected(user_index & 0xFF)) {
      FullGamepad(caps);
      return X_ERROR_SUCCESS;
    }
    const u32 result = SystemGetCapabilities(user_index, flags, caps);
    // Keyboard and mouse in the menus (shared/input/menu_kbm.h): with no controller 1, the keyboard is one.
    const bool gamepad = !(flags & 0xFF) || (flags & kXInputFlagGamepad);
    if (result != X_ERROR_SUCCESS && caps && gamepad && nhl::menu_kbm::StandsIn(any ? 0 : (user_index & 0xFF))) {
      FullGamepad(caps);
      return X_ERROR_SUCCESS;
    }
    return result;
  }
  if ((flags & 0xFF) && (flags & kXInputFlagGamepad) == 0) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & kXInputFlagAnyUser)) {
    actual_user_index = 0;
  }
  bool connected = false;
  nhl::netplay::IsUserConnected(actual_user_index, &connected);
  if (!connected) return X_ERROR_DEVICE_NOT_CONNECTED;

  FullGamepad(caps);
  return X_ERROR_SUCCESS;
}

// A standard wired gamepad with every control present.
void FullGamepad(ppc_ptr_t<rex::input::X_INPUT_CAPABILITIES> caps) {
  rex::input::X_INPUT_CAPABILITIES* dst = caps;
  std::memset(dst, 0, sizeof(*dst));
  dst->type = kXInputDevTypeGamepad;
  dst->sub_type = kXInputDevSubTypeGamepad;
  dst->gamepad.buttons = 0xFFFF;
  dst->gamepad.left_trigger = 0xFF;
  dst->gamepad.right_trigger = 0xFF;
  dst->gamepad.thumb_lx = int16_t(0xFFC0);
  dst->gamepad.thumb_ly = int16_t(0xFFC0);
  dst->gamepad.thumb_rx = int16_t(0xFFC0);
  dst->gamepad.thumb_ry = int16_t(0xFFC0);
  dst->vibration.left_motor_speed = 0xFFFF;
  dst->vibration.right_motor_speed = 0xFFFF;
}

u32 NhlXamInputGetKeystrokeEx(mapped_u32 user_index_ptr, u32 flags,
                              ppc_ptr_t<rex::input::X_INPUT_KEYSTROKE> keystroke) {
  if (!nhl::netplay::Active()) {
    return rex::kernel::xam::XamInputGetKeystrokeEx_entry(user_index_ptr, flags, keystroke);
  }
  return X_ERROR_EMPTY;
}

#endif
// Desync diagnostics: calls into the guest's main RNG generator, per
// (state pointer, return address). Diffing two peers' dumps shows which call
// sites draw a different number of numbers.
std::mutex g_rng_mu;
std::map<std::pair<uint32_t, uint32_t>, uint64_t> g_rng_calls;

}  // namespace

namespace nhl::netplay {
void DumpRngCallers(FILE* f) {
  std::lock_guard<std::mutex> lock(g_rng_mu);
  for (const auto& [key, n] : g_rng_calls) {
    std::fprintf(f, "%08x %08x %llu\n", key.first, key.second, (unsigned long long)n);
  }
}
}  // namespace nhl::netplay

// RNG generator (r3 = state); see kGuestRngs in online/client/netplay/netplay.cpp.
REX_HOOK_RAW(sub_82775E30) {
  if (nhl::netplay::Active()) {
    std::lock_guard<std::mutex> lock(g_rng_mu);
    ++g_rng_calls[{ctx.r3.u32, static_cast<uint32_t>(ctx.lr)}];
  }
  __imp__sub_82775E30(ctx, base);
}

// RNG seed (r3 = seed; the game passes a system-time word from a boot thread,
// which lands on different frames per peer). Once synced, substitute the shared
// seed, varied per call so repeated seedings still differ from each other.
// NHL_DET_RNGSEED=<u32> pins the boot seed instead (a referee rebuilding a match
// from its tick log); the only call is sub_828B0720's at boot.
std::atomic<uint32_t> g_seed_calls{0};

REX_HOOK_RAW(sub_82775F68) {
  if (const char* e = std::getenv("NHL_DET_RNGSEED"); e && *e) {
    char* end = nullptr;
    errno = 0;
    const unsigned long long v = std::strtoull(e, &end, 0);
    if (end == e || *end || errno || v > 0xFFFFFFFFull) {
      REXLOG_WARN("[det] NHL_DET_RNGSEED='{}' is not a valid u32; seed left alone", e);
    } else {
      const uint32_t seed = uint32_t(v);
      REXLOG_INFO("[det] NHL_DET_RNGSEED: guest RNG seed {:08X} -> {:08X} (lr={:08X})", ctx.r3.u32,
                  seed, static_cast<uint32_t>(ctx.lr));
      ctx.r3.u64 = seed;
    }
  }
  uint32_t shared;
  if (nhl::netplay::Active() && nhl::netplay::SharedRngSeed(&shared)) {
    const uint32_t n = g_seed_calls.fetch_add(1, std::memory_order_relaxed);
    const uint32_t seed = shared ^ (n * 0x9E3779B9u);
    REXLOG_INFO("[netplay] guest RNG seed {:08X} -> {:08X} (call {}, lr={:08X})", ctx.r3.u32,
                seed, n, static_cast<uint32_t>(ctx.lr));
    ctx.r3.u64 = seed;
  }
  __imp__sub_82775F68(ctx, base);
}

namespace nhl {
void ThreadProbeOnFrame();  // shared/diagnostics/thread_probe.cpp
void ThreadProbeMark(const PPCContext& ctx, const char* what);
void ScoreProbeOnFrame();  // online/client/diagnostics/score_probe.cpp
namespace visual_integrity_diag { void OnFrame(); }
namespace faceoff_diag { void OnFrame(); }  // shared/diagnostics/faceoff_diag.cpp
}

// Input-manager update: reads all four pads (XamInputGetState) and folds them
// into the device-state objects gameplay reads. The game runs it on its own
// input thread on a ~120 Hz timer, so how many updates land in a frame - and
// which frame's synced pad each one sees - differs per peer. Under netplay the
// input thread's calls are dropped and the VdSwap hook runs exactly one update
// per frame instead, at the frame boundary.
REX_HOOK_RAW(sub_828972A8) {
#ifndef __APPLE__
  nhl::ThreadProbeMark(ctx, "InputManagerUpdate");
#endif
  if (nhl::netplay::Active() && !nhl::netplay::OnFrameThread()) {
    uint32_t prev = g_input_manager.exchange(ctx.r3.u32, std::memory_order_relaxed);
    if (prev != ctx.r3.u32) {
      REXLOG_INFO("[netplay] input manager {:08X}: updates moved to the frame boundary",
                  ctx.r3.u32);
    }
    return;
  }
  __imp__sub_828972A8(ctx, base);
}

// Frame boundary: advance the lockstep frame, run the frame's one input-manager
// update with the new synced pads, then the SDK swap.
REX_HOOK_RAW(__imp__VdSwap) {
#ifndef __APPLE__
  nhl::ThreadProbeMark(ctx, "VdSwap");
  nhl::ThreadProbeOnFrame();
#endif
  nhl::netplay::OnFrame();
#ifndef __APPLE__
  nhl::ScoreProbeOnFrame();
  nhl::visual_integrity_diag::OnFrame();
  nhl::faceoff_diag::OnFrame();
#endif
  nhl::probe::OnPresent();
  if (nhl::netplay::Active()) {
    if (uint32_t mgr = g_input_manager.load(std::memory_order_relaxed)) {
      rex::CallFrame frame(ctx);
      frame.ctx.r3.u64 = mgr;
      frame.ctx.lr = ctx.lr;
      __imp__sub_828972A8(frame.ctx, base);
    }
  }
#ifdef __APPLE__
  static auto swap = KernelImport("__imp__VdSwap");
  swap(ctx, base);
  nhl::netplay::swaps.fetch_add(1, std::memory_order_relaxed);
}
#else
  rex::ppc::HostToGuestFunction<&rex::kernel::xboxkrnl::VdSwap_entry>(ctx, base);
}
REX_HOOK(__imp__XamInputGetCapabilities, NhlXamInputGetCapabilities);
REX_HOOK(__imp__XamInputGetKeystrokeEx, NhlXamInputGetKeystrokeEx);

#endif
