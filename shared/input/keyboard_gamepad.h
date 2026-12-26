#pragma once

#include <SDL3/SDL.h>

namespace nhl {

// Only the automated NHL_VPAD_STDIN runner attaches a separate device.
class VirtualGamepad {
 public:
  VirtualGamepad() = default;
  VirtualGamepad(const VirtualGamepad&) = delete;
  VirtualGamepad& operator=(const VirtualGamepad&) = delete;
  ~VirtualGamepad() { Close(); }

  bool Open(const char* name) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
    desc.nhats = 1;
    desc.vendor_id = 0x045E;
    desc.product_id = 0x028E;
    desc.name = name;
    id_ = SDL_AttachVirtualJoystick(&desc);
    joystick_ = id_ ? SDL_OpenJoystick(id_) : nullptr;
    if (!joystick_) {
      Close();
    }
    return joystick_ != nullptr;
  }

  void Close() {
    if (joystick_) {
      SDL_CloseJoystick(joystick_);
      joystick_ = nullptr;
    }
    if (id_) {
      SDL_DetachVirtualJoystick(id_);
      id_ = 0;
    }
  }

  SDL_JoystickID id() const { return id_; }
  SDL_Joystick* get() const { return joystick_; }

 private:
  SDL_JoystickID id_ = 0;
  SDL_Joystick* joystick_ = nullptr;
};

}  // namespace nhl
