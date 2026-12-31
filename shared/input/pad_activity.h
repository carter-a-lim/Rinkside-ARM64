#pragma once

// How often the player did something with a controller (or the keyboard and mouse as one): every new
// button or trigger press, and every push of a stick to a new direction. A stick or button held down
// (a rubber band, a coin on a trigger) counts once, and so does the same press again and again (an
// auto-clicker on A): an action counts when it differs from the one before. Fed by the XamInputGetState hook
// (shared/input/input_block.cpp; macOS: shared/app/macos/netplay_imports.inc) with what the game itself receives.
#include <cstdint>

namespace nhl::pad_activity {

// One poll's answer: the buttons, triggers (0-255) and sticks (-32768..32767) of a pad.
void Sample(uint32_t pad, uint16_t buttons, uint8_t lt, uint8_t rt, int16_t lx, int16_t ly, int16_t rx, int16_t ry);

// The same from the SDK's X_INPUT_STATE.
template <typename State>
void Sample(uint32_t pad, const State& s) {
  const auto& g = s.gamepad;
  Sample(pad, uint16_t(g.buttons), uint8_t(g.left_trigger), uint8_t(g.right_trigger), int16_t(g.thumb_lx),
         int16_t(g.thumb_ly), int16_t(g.thumb_rx), int16_t(g.thumb_ry));
}

// Rising edges per controller for A, B, X and Y (indices 0 to 3).
uint32_t FacePresses(unsigned pad, unsigned button);

// Actions of every pad since the process started; take a difference for a match.
uint32_t Count();

// How much of what the player did since `from` (a Count()) is a macro's: the share, 0..1, of its runs of
// kRun actions that also come at another time with every gap between them the same to kSameMs. A looped
// macro's nearly all do; a person repeats moves, but not their timing ten times over.
inline constexpr uint32_t kRun = 10, kSameMs = 40;
float Repeated(uint32_t from);

}  // namespace nhl::pad_activity
