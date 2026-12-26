#pragma once
#include <rex/xam/input.h>
#include <rex/hid/pad.h>
namespace rex::input {
using rex::xam::X_INPUT_STATE;
using rex::xam::X_INPUT_GAMEPAD;
using rex::xam::X_INPUT_VIBRATION;
using rex::xam::X_INPUT_CAPABILITIES;
inline constexpr auto X_INPUT_GAMEPAD_GUIDE = rex::hid::kPadGuide;
inline constexpr auto X_INPUT_GAMEPAD_A = rex::hid::kPadA;
inline constexpr auto X_INPUT_GAMEPAD_B = rex::hid::kPadB;
inline constexpr auto X_INPUT_GAMEPAD_X = rex::hid::kPadX;
inline constexpr auto X_INPUT_GAMEPAD_Y = rex::hid::kPadY;
inline constexpr auto X_INPUT_GAMEPAD_LEFT_SHOULDER = rex::hid::kPadLeftShoulder;
inline constexpr auto X_INPUT_GAMEPAD_RIGHT_SHOULDER = rex::hid::kPadRightShoulder;
inline constexpr auto X_INPUT_GAMEPAD_LEFT_THUMB = rex::hid::kPadLeftThumb;
inline constexpr auto X_INPUT_GAMEPAD_RIGHT_THUMB = rex::hid::kPadRightThumb;
inline constexpr auto X_INPUT_GAMEPAD_BACK = rex::hid::kPadBack;
inline constexpr auto X_INPUT_GAMEPAD_START = rex::hid::kPadStart;
inline constexpr auto X_INPUT_GAMEPAD_DPAD_UP = rex::hid::kPadDPadUp;
inline constexpr auto X_INPUT_GAMEPAD_DPAD_DOWN = rex::hid::kPadDPadDown;
inline constexpr auto X_INPUT_GAMEPAD_DPAD_LEFT = rex::hid::kPadDPadLeft;
inline constexpr auto X_INPUT_GAMEPAD_DPAD_RIGHT = rex::hid::kPadDPadRight;
}
