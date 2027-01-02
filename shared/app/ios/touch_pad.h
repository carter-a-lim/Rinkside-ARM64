// iOS TouchPad: turns the overlay's control state into VirtualGamepad writes
// (shared/input/keyboard_gamepad.h) and owns the virtual pad lifecycle.
// Replaces KeyboardGamepad in the game loop on iOS (shared/app/macos/main.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "shared/input/keyboard_gamepad.h"
#include "shared/input/touch_controls.h"

namespace nhl::ios {

class TouchPad {
 public:
  TouchPad();
  ~TouchPad();
  TouchPad(const TouchPad&) = delete;
  TouchPad& operator=(const TouchPad&) = delete;

  // Once per game frame, on the main thread, after RunFrame().
  void Update();

 private:
  void RefreshController(int64_t now_ms);
  void ReadGameState(int64_t now_ms);
  void StepSide(int64_t now_ms);
  void WritePad(const nhl::touch::PadOutput& out);

  nhl::VirtualGamepad pad_;
  nhl::touch::PadOutput previous_{};
  bool pad_open_ = false;
  bool external_pad_ = false;
  std::string external_name_;
  int64_t next_scan_ms_ = 0;
  bool capture_menu_ = false;
  bool menu_open_ = false;
  bool faceoff_active_ = false;
  int64_t faceoff_grace_until_ms_ = 0;
  bool scheme_skill_stick_ = true;
  nhl::touch::Scheme scheme_ = nhl::touch::Scheme::SkillStick;
  nhl::touch::Side side_ = nhl::touch::Side::Offense;
  bool plays_open_ = false;
  int side_target_ = 0;  // 0 none, 1 away, 2 home
  int side_steps_ = 0;
  int64_t next_side_step_ms_ = 0;
  std::vector<nhl::touch::MenuTarget> targets_;
};

}  // namespace nhl::ios
