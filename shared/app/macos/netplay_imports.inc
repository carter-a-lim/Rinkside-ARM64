#include "online/client/match/private_roster.h"
#include <chrono>
#include "online/client/social/friends_invites.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "online/client/profile/konami.h"
#include "online/client/profile/level_card.h"
// Included by netplay_hooks.cpp. Resolve the original import from this app's
// kernel module, never through the executable's own interposed symbol.
#include "shared/app/macos/netplay.h"
#include "shared/app/macos/social.h"
#include "offline/franchise/live_start.h"
#include "shared/input/pad_activity.h"
#include "shared/input/menu_kbm.h"
#include "shared/input/pad_tuning.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/netplay/sim_pass.h"
#include "shared/app/macos/kernel_import.h"
namespace {
std::atomic<uint32_t> g_input_manager{0};

// Match the local pad path in input_block.cpp. Catch-up can cross a whole
// intermission in under a second. The match never receives these menu taps.
void TapSpectatorConfirm(rex::input::X_INPUT_STATE& state) {
  const bool leftover = nhl::midjoin::CloseLeftoverScreen();
  if (!leftover && !nhl::observer::AutoConfirm()) return;
  using namespace std::chrono;
  const auto ms = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
  const bool down = leftover || ms % 500 < 120;
  if (down) state.gamepad.buttons = uint16_t(state.gamepad.buttons) | rex::input::X_INPUT_GAMEPAD_A;
  state.packet_number = uint32_t(state.packet_number) + uint32_t(2 * (ms / 500) + down);
}
}

REX_HOOK_RAW(__imp__XamInputGetState) {
  static auto original = KernelImport("__imp__XamInputGetState");
  uint32_t flags = ctx.r4.u32, user = ctx.r3.u32;
  if ((user & 255) == 255 || (flags & (1u << 30))) user = 0;
  if (!nhl::netplay::Active()) {
    if (user && nhl::pad_tuning::IgnoreExtraPads()) {
      ctx.r3.u64 = 0x48F;
      return;
    }
    const auto ptr = ctx.r5.u32;
    original(ctx, base);
    if (ptr && (!(flags & 255) || (flags & 1))) {
      auto* state = reinterpret_cast<rex::input::X_INPUT_STATE*>(REX_RAW_ADDR(ptr));
      uint32_t result = ctx.r3.u32;
      if (!result) nhl::pad_tuning::Apply(user, state);
      nhl::menu_kbm::Apply(user, &result, state);
      ctx.r3.u64 = result;
      if (result) return;
      if (nhl::live::FilterPad(user, state->gamepad.buttons)) state->gamepad = {};
      if (nhl::social::Capturing() || nhl::level_card::HoldsInput() || nhl::menu_kbm::editing_keys)
        state->gamepad = {};
      if (user == 0) TapSpectatorConfirm(*state);
      // SDL opens the native invite picker. Keep the same click out of the stock friends screen.
      const auto buttons = uint16_t(state->gamepad.buttons);
      if ((buttons & rex::input::X_INPUT_GAMEPAD_LEFT_THUMB) && nhl::online::LeftStickInvites())
        state->gamepad.buttons = buttons & ~rex::input::X_INPUT_GAMEPAD_LEFT_THUMB;
      if (nhl::online::custom::BlockStart())
        state->gamepad.buttons = uint16_t(state->gamepad.buttons) & ~0x1010u; // A and Start
      if (nhl::online::custom::BlockPublic()) state->gamepad.right_trigger = 0; // Make Session Public
      nhl::konami::Sample(user, 0, state);
      nhl::pad_activity::Sample(user, *state);  // HUT's coins for an AFK match (online/client/hut/hut_coins.cpp)
    }
    return;
  }
  uint32_t result = 0x48F;
  rex::input::X_INPUT_STATE state{};
  if (!(flags & 255) || (flags & 1)) nhl::netplay::GetState(user, &state, &result);
  if (!result && ctx.r5.u32) std::memcpy(REX_RAW_ADDR(ctx.r5.u32), &state, sizeof(state));
  ctx.r3.u64 = result;
}

// Only the local player's motor requests belong on this device.
REX_HOOK_RAW(__imp__XamInputSetState) {
  static auto original = KernelImport("__imp__XamInputSetState");
  const bool direct = nhl::netplay::Active();
  if (!ctx.r5.u32 || (!direct && !nhl::pad_tuning::RumbleChanged())) return original(ctx, base);
  uint32_t user = ctx.r3.u32;
  if ((user & 255) == 255) user = 0;
  if (direct && user != nhl::netplay::LocalSlot()) {
    ctx.r3.u64 = user > 1 ? 0x48F : 0;
    return;
  }
  const auto motors = nhl::pad_tuning::Rumble(
      *reinterpret_cast<const rex::input::X_INPUT_VIBRATION*>(REX_RAW_ADDR(ctx.r5.u32)));
  rex::hid::PadVibration output{};
  output.left_motor = motors.left_motor_speed;
  output.right_motor = motors.right_motor_speed;
  ctx.r3.u64 = nhl::netplay::input && nhl::netplay::input->SetVibration(direct ? 0 : user, output)
                   ? 0 : 0x48F;
}

REX_HOOK_RAW(__imp__XamInputGetCapabilities) {
  static auto original = KernelImport("__imp__XamInputGetCapabilities");
  uint32_t flags = ctx.r4.u32, user = ctx.r3.u32;
  if ((user & 255) == 255 || (flags & (1u << 30))) user = 0;
  if (!nhl::netplay::Active()) {
    if (user && nhl::pad_tuning::IgnoreExtraPads()) {
      ctx.r3.u64 = 0x48F;
      return;
    }
    const auto ptr = ctx.r5.u32;
    original(ctx, base);
    if (!ctx.r3.u32 || !ptr || !nhl::menu_kbm::StandsIn(user) || ((flags & 255) && !(flags & 1))) return;
    ctx.r5.u64 = ptr;
  }
  ctx.r3.u64 = 0x48F;
  if (user > 1 || ((flags & 255) && !(flags & 1)) || !ctx.r5.u32) return;
  rex::input::X_INPUT_CAPABILITIES caps{};
  caps.type = caps.sub_type = 1;
  caps.gamepad.buttons = 0xFFFF;
  caps.gamepad.left_trigger = caps.gamepad.right_trigger = 0xFF;
  caps.gamepad.thumb_lx = caps.gamepad.thumb_ly = int16_t(0xFFC0);
  caps.gamepad.thumb_rx = caps.gamepad.thumb_ry = int16_t(0xFFC0);
  caps.vibration.left_motor_speed = caps.vibration.right_motor_speed = 0xFFFF;
  std::memcpy(REX_RAW_ADDR(ctx.r5.u32), &caps, sizeof(caps));
  ctx.r3.u64 = 0;
}

REX_HOOK_RAW(__imp__XamInputGetKeystrokeEx) {
  static auto original = KernelImport("__imp__XamInputGetKeystrokeEx");
  if (!nhl::netplay::Active() && !nhl::social::Capturing() && !nhl::menu_kbm::editing_keys) return original(ctx, base);
  ctx.r3.u64 = 0x10D2;  // ERROR_EMPTY
}
namespace {
