// Guest controller-input block for the enhancements overlay (Vulkan build only).
//
// While the overlay is open we want the game to ignore the pad (so navigating
// the menu doesn't also drive gameplay), but the overlay itself must still read
// the controller. The SDK input drivers' GetState ignores the per-driver active
// callback, so that mechanism can't gate controller input. The clean seam is the
// guest-only entry point XamInputGetState: the recomp dispatch table maps guest
// address 0x8398CD6C -> __imp__XamInputGetState, so defining that symbol here
// overrides the SDK's. We replicate the SDK's flag/user handling exactly and,
// when the overlay flag is set, return a connected controller with neutral state.
//
// The overlay's own controller poll calls rex::input::InputSystem::GetState
// directly (not through xam), so it is unaffected — nav keeps working while the
// guest is blocked. This TU is compiled ONLY in the Vulkan build, so the default
// D3D12 build's input path is byte-for-byte unchanged.

#include "online/client/match/private_roster.h"
#include <cstdlib>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/runtime.h>             // Runtime (emulator()) full definition
#include <rex/system/kernel_state.h>  // REX_KERNEL_STATE

#include "shared/renderer/core/nhl_input_gate.h"
#include <chrono>

#include "shared/diagnostics/dev_pad.h"
#include "online/client/profile/konami.h"
#include "online/client/profile/level_card.h"
#include "offline/franchise/live_start.h"
#include "shared/input/menu_kbm.h"
#include "shared/diagnostics/menu_probe.h"
#include "online/client/netplay/netplay.h"
#include "shared/input/pad_activity.h"
#include "shared/input/pad_tuning.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "online/client/network/online.h"
#include "online/client/ui/nhl_spectator_menu.h"

namespace {

// Mirror the SDK xam_input.cpp constants.
constexpr uint32_t kXInputFlagGamepad = 0x01;
constexpr uint32_t kXInputFlagAnyUser = 1u << 30;
constexpr uint32_t kXErrorSuccess = 0x0;
constexpr uint32_t kXErrorDeviceNotConnected = 0x48F;

// NHL_INPUT_FOCUS=1 (tools/e2e/online_local.ps1 with two copies): only the copy
// whose window is in front reads the controller, so one physical pad can drive
// either game without steering both.
bool InputNeedsFocus() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_INPUT_FOCUS");
    return v && *v == '1';
  }();
  return on;
}

bool HasFocus() {
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

// The SDK's SDL driver posts an event pump to the UI thread on every
// GetState/GetCapabilities call. The game polls every pad several times a
// tick, so the sim thread paid a PostMessage syscall per call (~5% of its pass
// samples in the p1 profiles) and the UI thread pumped SDL nonstop. Reusing a
// pad's answer for a few ms keeps the pad as fresh as a 250 Hz poll.
// NHL_INPUT_POLL_MS=<ms> (0 = every call, as before).
}  // namespace

namespace nhl::input_poll {
int64_t ReuseTicks() {
  static const int64_t ticks = [] {
    const char* v = std::getenv("NHL_INPUT_POLL_MS");
    const long ms = (v && *v) ? std::strtol(v, nullptr, 10) : 4;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return ms > 0 ? int64_t(ms) * f.QuadPart / 1000 : 0;
  }();
  return ticks;
}

int64_t Now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
}  // namespace nhl::input_poll

namespace {

using nhl::input_poll::Now;
using nhl::input_poll::ReuseTicks;

// Per thread, so no lock: each guest thread that polls keeps its own copy.
struct CachedState {
  int64_t at = 0;
  uint32_t result = 0;
  rex::input::X_INPUT_STATE state{};
};
thread_local CachedState t_state[4];

uint32_t SystemGetState(uint32_t user_index, rex::input::X_INPUT_STATE* out) {
  auto* is = static_cast<rex::input::InputSystem*>(
      REX_KERNEL_STATE()->emulator()->input_system());
  if (!out || user_index >= 4 || !ReuseTicks()) return is->GetState(user_index, out);
  CachedState& c = t_state[user_index];
  const int64_t now = Now();
  if (!c.at || now - c.at >= ReuseTicks()) {
    c.result = is->GetState(user_index, &c.state);
    c.at = now;
  }
  // Like InputSystem::GetState, the state is written only on success.
  if (c.result == kXErrorSuccess) std::memcpy(out, &c.state, sizeof(*out));
  return c.result;
}

// The game is handed a right-stick press ("Invite Friends" in an online lobby):
// its friends-list call that follows opens the invite list (online/client).
// A left-stick press on an online game-setup screen (Team Play / EASHL side select,
// Versus team select) opens the invite list at once and never reaches the game: the
// game's own friends screen (Online Versus) has no RinkSide friends, its rows draw
// empty. Anywhere else (menus, loading screens, a match) the press is the game's.
thread_local bool t_left_stick_down[4];
void NoteInviteButton(uint32_t user_index, u32 result, rex::input::X_INPUT_STATE* state) {
  if (result != kXErrorSuccess) return;
  const uint16_t buttons = uint16_t(state->gamepad.buttons);
  if (buttons & rex::input::X_INPUT_GAMEPAD_RIGHT_THUMB) nhl::online::NoteInviteButton();
  bool& was_down = t_left_stick_down[user_index & 3];
  const bool down = (buttons & rex::input::X_INPUT_GAMEPAD_LEFT_THUMB) != 0;
  if (down && nhl::online::LeftStickInvites()) {
    if (!was_down) nhl::online::OpenInvites();
    state->gamepad.buttons = uint16_t(buttons & ~rex::input::X_INPUT_GAMEPAD_LEFT_THUMB);
  }
  was_down = down;
}

// A spectator's intermission screens wait for A (nhl::observer::AutoConfirm): pad 0 taps it,
// 120 ms in every 0.5 s, focused or not. A spectator's pad never reaches the match. (Every 1.5 s
// was too slow for a copy catching up at x8: it went through an intermission in under a second
// with its EASHL Coach Feedback screen still up, and took a position with it open: rig runs 63-66.)
void TapSpectatorConfirm(uint32_t user_index, u32 result, rex::input::X_INPUT_STATE* s) {
  if (user_index != 0 || result != kXErrorSuccess) return;
  // A joiner's leftover screen (midjoin::CloseLeftoverScreen): its own 0.4 s pulses.
  const bool leftover = nhl::midjoin::CloseLeftoverScreen();
  if (!leftover && !nhl::observer::AutoConfirm()) return;
  const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch()).count();
  const bool down = leftover || ms % 500 < 120;
  if (down) s->gamepad.buttons = uint16_t(uint16_t(s->gamepad.buttons) | rex::input::X_INPUT_GAMEPAD_A);
  // A new packet number with every press and release, so the game sees each change.
  s->packet_number = uint32_t(s->packet_number) + uint32_t(2 * (ms / 500) + (down ? 1 : 0));
}

u32 NhlXamInputGetState(u32 user_index, u32 flags,
                        ppc_ptr_t<rex::input::X_INPUT_STATE> input_state) {
  // Same flag/user handling as the SDK's XamInputGetState_entry.
  if ((flags & 0xFF) && (flags & kXInputFlagGamepad) == 0) {
    return kXErrorDeviceNotConnected;
  }
  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & kXInputFlagAnyUser)) {
    actual_user_index = 0;
  }

  // Netplay: pads 0/1 come from the lockstep stream on both machines. Checked
  // before the overlay block - a local overlay must not change what the guest
  // sees, or the two simulations diverge.
  if (input_state) {
    uint32_t result = 0;
    rex::input::X_INPUT_STATE* dst = input_state;
    if (nhl::netplay::GetState(actual_user_index, dst, &result)) {
      return result;
    }
    // The scripted test pad is gated like a real one, so a test sees what a
    // player would (focus aside: test copies run in the background).
    if (nhl::dev_pad::GetState(actual_user_index, dst, &result)) {
      if (result == kXErrorSuccess) nhl::pad_tuning::Apply(actual_user_index, dst);
      // Only mixed-input rigs opt in. Normal scripted runs isolate each pad.
      static const bool mixed = std::getenv("NHL_DEV_PAD_KBM") != nullptr;
      if (mixed) nhl::menu_kbm::Apply(actual_user_index, &result, dst);
      if (result == kXErrorSuccess && (nhl::g_block_guest_input.load(std::memory_order_relaxed) ||
                                       nhl::g_chat_typing.load(std::memory_order_relaxed) || nhl::level_card::HoldsInput() || nhl::spectator_menu::HoldsInput())) {
        std::memset(dst, 0, sizeof(*dst));
      }
      if (result == kXErrorSuccess) nhl::menu_kbm::FilterButtons(dst);
      TapSpectatorConfirm(actual_user_index, result, dst);
      NoteInviteButton(actual_user_index, result, dst);
      nhl::konami::Sample(actual_user_index, result, dst);
      nhl::menu_kbm::TitleAnyButton(actual_user_index, result, dst);
      return result;
    }
  }

  // Advanced controller settings: "ignore extra controllers" unplugs pads 2-4 (a ghost
  // copy of the real pad from Steam Input / DS4Windows / BetterJoy); pad 0 is tuned.
  if (actual_user_index != 0 && nhl::pad_tuning::IgnoreExtraPads()) return kXErrorDeviceNotConnected;
  uint32_t result = SystemGetState(actual_user_index, input_state);
  if (input_state && result == kXErrorSuccess) {
    rex::input::X_INPUT_STATE* dst = input_state;
    nhl::pad_tuning::Apply(actual_user_index, dst);
    nhl::menu_kbm::FilterButtons(dst);
  }
  if (input_state) {
    rex::input::X_INPUT_STATE* dst = input_state;
    nhl::menu_kbm::Apply(actual_user_index, &result, dst);
  }
  // Overlay open -> the controller stays as connected (or not) as it really is,
  // with a neutral state (zero == no buttons, sticks centered; works for the
  // big-endian guest fields too). Reporting every slot as connected would make
  // the game see extra pads join.
  if ((nhl::g_block_guest_input.load(std::memory_order_relaxed) ||
       nhl::g_chat_typing.load(std::memory_order_relaxed) || nhl::level_card::HoldsInput() || nhl::spectator_menu::HoldsInput() ||
       (InputNeedsFocus() && !HasFocus())) &&
      input_state && result == kXErrorSuccess) {
    rex::input::X_INPUT_STATE* dst = input_state;
    std::memset(dst, 0, sizeof(*dst));
  }
  if (input_state) {
    if (result == kXErrorSuccess && nhl::live::FilterPad(actual_user_index, input_state->gamepad.buttons))
      input_state->gamepad = {};
    TapSpectatorConfirm(actual_user_index, result, input_state);
    NoteInviteButton(actual_user_index, result, input_state);
    {
      rex::input::X_INPUT_STATE* dst = input_state;
      nhl::konami::Sample(actual_user_index, result, dst);
      nhl::menu_kbm::TitleAnyButton(actual_user_index, result, dst);
    }
    if (actual_user_index == 0 && result == kXErrorSuccess)
      nhl::menu_probe::PadSampled(input_state->gamepad.buttons);
  }
  return result;
}

// What the game was answered also counts the player's actions (HUT's coins for an AFK match,
// online/client/hut/hut_coins.cpp).
u32 CountedXamInputGetState(u32 user_index, u32 flags, ppc_ptr_t<rex::input::X_INPUT_STATE> input_state) {
  const u32 result = NhlXamInputGetState(user_index, flags, input_state);
  if (input_state && result == kXErrorSuccess) {
    const uint32_t pad = (user_index & 0xFF) == 0xFF || (flags & kXInputFlagAnyUser) ? 0 : uint32_t(user_index);
    if (nhl::online::custom::BlockStart())
      input_state->gamepad.buttons = uint16_t(input_state->gamepad.buttons) & ~0x1010u; // A and Start
    if (nhl::online::custom::BlockPublic()) input_state->gamepad.right_trigger = 0; // Make Session Public
    const rex::input::X_INPUT_STATE* s = input_state;
    nhl::pad_activity::Sample(pad, *s);
  }
  return result;
}

// Rumble strength (advanced controller settings, pad_rumble): the game's vibration,
// scaled, on a copy (the guest's own struct is left as the game wrote it). Same user
// handling as the SDK's XamInputSetState_entry.
u32 NhlXamInputSetState(u32 user_index, u32 unk, ppc_ptr_t<rex::input::X_INPUT_VIBRATION> vibration) {
  (void)unk;
  if (!vibration) return 0x80070057;  // X_ERROR_BAD_ARGUMENTS
  uint32_t actual_user_index = user_index;
  if ((user_index & 0xFF) == 0xFF) actual_user_index = 0;
  if (actual_user_index != 0 && nhl::pad_tuning::IgnoreExtraPads()) return kXErrorDeviceNotConnected;
  auto* is = static_cast<rex::input::InputSystem*>(REX_KERNEL_STATE()->emulator()->input_system());
  const rex::input::X_INPUT_VIBRATION* src = vibration;
  rex::input::X_INPUT_VIBRATION scaled = nhl::pad_tuning::Rumble(*src);
  return is->SetState(actual_user_index, &scaled);
}

}  // namespace

// Override the guest imports (no registrar needed: the dispatch table references
// the symbols directly).
REX_HOOK(__imp__XamInputGetState, CountedXamInputGetState);
REX_HOOK(__imp__XamInputSetState, NhlXamInputSetState);
