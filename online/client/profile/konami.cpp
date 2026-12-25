#include "online/client/profile/konami.h"

#ifdef __APPLE__
#include "online/client/profile/account.h"
#include "online/client/social/chat.h"
#include <thread>
#endif
#include <array>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include <rex/logging.h>

#include "online/client/ui/nhl_scorer_backgrounds.h"
#include "shared/performance/frame_pacing.h"

namespace nhl::konami {
namespace {
using namespace rex::input;

// The buttons the code is made of, and their letters.
constexpr struct {
  uint16_t mask;
  char letter;
} kKeys[] = {
    {X_INPUT_GAMEPAD_DPAD_UP, 'U'},   {X_INPUT_GAMEPAD_DPAD_DOWN, 'D'}, {X_INPUT_GAMEPAD_DPAD_LEFT, 'L'},
    {X_INPUT_GAMEPAD_DPAD_RIGHT, 'R'}, {X_INPUT_GAMEPAD_B, 'B'},         {X_INPUT_GAMEPAD_A, 'A'},
};
// Buttons that break the sequence when pressed (the guide button and the triggers don't count).
constexpr uint16_t kOthers = X_INPUT_GAMEPAD_X | X_INPUT_GAMEPAD_Y | X_INPUT_GAMEPAD_LEFT_SHOULDER |
                             X_INPUT_GAMEPAD_RIGHT_SHOULDER | X_INPUT_GAMEPAD_START | X_INPUT_GAMEPAD_BACK |
                             X_INPUT_GAMEPAD_LEFT_THUMB | X_INPUT_GAMEPAD_RIGHT_THUMB;
constexpr size_t kLength = 10;

struct Pad {
  uint16_t held = 0;
  std::array<char, kLength> last{};  // the latest presses, oldest first
};
std::mutex g_mutex;
Pad g_pads[4];

bool Log() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_KONAMI_LOG");
    return v && *v == '1';
  }();
  return on;
}

void Press(Pad& pad, char letter) {
  std::memmove(pad.last.data(), pad.last.data() + 1, kLength - 1);
  pad.last[kLength - 1] = letter;
}
}  // namespace

void Sample(uint32_t user, uint32_t result, const X_INPUT_STATE* state) {
  if (user >= 4 || !state || result != 0) return;
  const uint16_t now = uint16_t(state->gamepad.buttons);
  std::lock_guard lock(g_mutex);
  Pad& pad = g_pads[user];
  const uint16_t pressed = uint16_t(now & ~pad.held);
  pad.held = now;
  if (!pressed) return;
  if (nhl::frame_pacing::InGameplay()) {
    pad.last.fill(0);
    return;
  }
  if (pressed & kOthers) {
    pad.last.fill(0);
    return;
  }
  bool took = false;
  for (const auto& k : kKeys) {
    if (!(pressed & k.mask)) continue;
    Press(pad, k.letter);
    took = true;
    if (Log()) REXLOG_INFO("[konami] pad {} pressed {}", user, k.letter);
  }
  if (!took || std::memcmp(pad.last.data(), kCode, kLength) != 0) return;
  pad.last.fill(0);
  REXLOG_INFO("[konami] code entered on pad {}", user);
#ifdef __APPLE__
  std::thread([] {
    std::string id;
    const auto error = nhl::account::UnlockCardSecret(kCode, &id);
    nhl::chat::PostMatchNotice("Player card", error.empty() ? "Unlocked " + id : error);
  }).detach();
#else
  nhl::ui::scorer_backgrounds::UnlockSecret(kCode);
#endif
}

}  // namespace nhl::konami
