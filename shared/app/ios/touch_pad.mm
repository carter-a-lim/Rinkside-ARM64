// iOS TouchPad: overlay control state -> VirtualGamepad (SDL virtual joystick)
// and the game-state reads that pick the layout, side and menu targets.
// Specs: specs/ios-touch-controls.md §2, §4.2, §7; specs/ios-menu-nav.md §2-§6.
#include "shared/app/ios/touch_pad.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>

#include "generated/default/nhllegacy_init.h"
#include "online/client/lobby/lobby_pictures.h"
#include "online/client/lobby/lobby_sessions.h"
#include "shared/app/ios/touch_overlay.h"
#include "shared/app/macos/netplay.h"
#include "shared/input/menu_kbm.h"
#include "shared/performance/frame_pacing.h"

namespace nhl::ios {
namespace {

constexpr uint32_t kSettings = 0x83BD3074;  // online/client/spectating/midjoin_controls.cpp
constexpr uint32_t kScheme = 3193;
constexpr uint32_t kSitcom = 0x83C1D220;    // u32: SITCOM state (3 = FACEOFF)
constexpr uint32_t kPuck = 0x83C1D274;      // u32: the puck object
constexpr uint32_t kObjects = 0x83C1D318;   // u32[40]: players by object index
constexpr uint32_t kOwnerOffset = 180;      // puck object: carrier's object index
constexpr uint32_t kControllerOffset = 0x22C;  // player object: controller index (>= 0 human)
// Keep the faceoff pad through the drop: the draw is read as the puck goes
// live, so a button held at the SITCOM FACEOFF -> GAME_ON switch stays down
// for this long instead of releasing with the mode change.
constexpr int64_t kFaceoffGraceMs = 250;

std::string Normalize(std::string s) {
  std::string out;
  for (char c : s) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (!out.empty() && out.back() != ' ') out += ' ';
    } else {
      out += char(std::tolower(static_cast<unsigned char>(c)));
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

}  // namespace

TouchPad::TouchPad() = default;

TouchPad::~TouchPad() { pad_.Close(); }

void TouchPad::Update() {
  const int64_t now = nhl::touch::NowMs();
  if (!capture_menu_) {
    // The menu-field capture is normally switched on by the PC overlay
    // (shared/renderer/core/nhl_overlay.cpp), which is not compiled on iOS.
    nhl::lobby_pictures::CaptureMenu(true);
    capture_menu_ = true;
  }
  RefreshController(now);
  ReadGameState(now);

  auto& rec = OverlayRecognizer();
  if (rec.TakePanelTap()) OpenOverlayPanel();
  if (rec.TakePlaysTap()) plays_open_ = true;
  uint32_t plays_choice = 0;
  if (rec.TakePlaysClosed()) {
    plays_open_ = false;
    plays_choice = rec.TakePlaysChoice();
  }
  StepSide(now);

  nhl::touch::Mode mode = nhl::touch::Mode::Hidden;
  if (OverlayPanelOpen() || !OverlayAppActive() || external_pad_) {
    mode = nhl::touch::Mode::Hidden;
    plays_open_ = false;
    plays_choice = 0;
    faceoff_grace_until_ms_ = 0;
  } else if (plays_open_) {
    mode = nhl::touch::Mode::Plays;
  } else if (menu_open_) {
    mode = nhl::touch::Mode::Menu;
  } else if (faceoff_active_ || now < faceoff_grace_until_ms_) {
    mode = nhl::touch::Mode::Faceoff;
  } else {
    mode = nhl::touch::Mode::Gameplay;
  }
  SetOverlayMode(mode);
  SetOverlayScheme(scheme_);
  SetOverlaySide(side_);
  if (mode == nhl::touch::Mode::Menu) {
    SetOverlayMenuTargets(targets_.data(), int(targets_.size()));
  } else {
    SetOverlayMenuTargets(nullptr, 0);
  }
  // Pulses that belong to the new mode go in after SetOverlayMode (a mode
  // change releases everything first).
  if (mode != nhl::touch::Mode::Hidden && TakeOverlayBackgroundPause()) rec.PulseStart(now);
  if (plays_choice) rec.PulseButtons(plays_choice, now);
  const nhl::touch::PadOutput out = ReadOverlayPad(now);
  WritePad(out);
}

void TouchPad::RefreshController(int64_t now_ms) {
  if (now_ms < next_scan_ms_) return;
  next_scan_ms_ = now_ms + 200;
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  bool external = false;
  std::string name;
  for (int i = 0; i < count; ++i) {
    if (pad_open_ && ids[i] == pad_.id()) continue;
    external = true;
    if (name.empty()) {
      const char* n = SDL_GetGamepadNameForID(ids[i]);
      if (n) name = n;
    }
  }
  if (ids) SDL_free(ids);
  external_pad_ = external;
  external_name_ = name;
  if (external) {
    // Detach the touch pad while a real controller is connected so the
    // controller gets user 0 even without hid.shared_pads.
    if (pad_open_) {
      pad_.Close();
      pad_open_ = false;
      previous_ = {};
    }
  } else if (!pad_open_) {
    if (pad_.Open("NHL Touch")) {
      pad_open_ = true;
      previous_ = {};
      SDL_SetJoystickVirtualAxis(pad_.get(), SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
      SDL_SetJoystickVirtualAxis(pad_.get(), SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
      std::fputs("NHL Touch controller connected.\n", stderr);
    }
  }
}

void TouchPad::ReadGameState(int64_t now_ms) {
  // On Apple InGameplay() is live play (sitcom GAME_ON, sub-state 1); menus,
  // pause, stoppages and the intro are all outside it. The puck-carrier side
  // read below only runs in live play.
  const bool live = nhl::frame_pacing::InGameplay();
  // The game presents at interval 1 (gameplay rate) during play and faceoffs,
  // and 2 in menus: MatchKeysActive() is that signal on Apple, where
  // InGameplay() is false during faceoffs and stoppages.
  menu_open_ = !nhl::menu_kbm::MatchKeysActive();

  // Scheme byte: 0 = Skill Stick (the default); anything else falls back to
  // the NHL 94 skin and the panel shows the reminder. The generated guest
  // loads read through a local `base` (the virtual membase).
  uint8_t* base = nhl::netplay::membase;
  // SITCOM state 3 = FACEOFF (the whole faceoff: cut-in, setup and draw).
  // Faceoff buttons replace the gameplay pad until the puck drops.
  const bool faceoff = base && REX_LOAD_U32(kSitcom) == 3;
  if (faceoff) {
    faceoff_active_ = true;
    faceoff_grace_until_ms_ = 0;
  } else if (faceoff_active_) {
    faceoff_active_ = false;
    faceoff_grace_until_ms_ = now_ms + kFaceoffGraceMs;
  }
  const uint32_t settings = base ? REX_LOAD_U32(kSettings) : 0;
  const uint8_t scheme = settings ? REX_LOAD_U8(settings + kScheme) : 0;
  scheme_skill_stick_ = scheme == 0;
  scheme_ = scheme_skill_stick_ ? nhl::touch::Scheme::SkillStick : nhl::touch::Scheme::Nhl94;

  // Puck carrier side: carrier on the user's team -> offense, opponent ->
  // defense; loose puck / stoppage keeps the last state (default offense).
  if (live && base) {
    uint32_t user_team = 0xFF;
    for (uint32_t i = 0; i < 40; ++i) {
      const uint32_t player = REX_LOAD_U32(kObjects + 4 * i);
      if (!player) continue;
      if (int8_t(REX_LOAD_U8(player + kControllerOffset)) == 0) {
        user_team = i < 20 ? 0 : 1;
        break;
      }
    }
    const uint32_t puck = REX_LOAD_U32(kPuck);
    const uint32_t owner = puck ? REX_LOAD_U32(puck + kOwnerOffset) : 0xFFFFFFFFu;
    if (owner < 40) {
      const uint32_t player = REX_LOAD_U32(kObjects + 4 * owner);
      if (player) {
        const uint32_t carrier_team = owner < 20 ? 0 : 1;
        if (user_team != 0xFF) {
          side_ = carrier_team == user_team ? nhl::touch::Side::Offense : nhl::touch::Side::Defense;
        } else {
          side_ = int8_t(REX_LOAD_U8(player + kControllerOffset)) >= 0
                      ? nhl::touch::Side::Offense
                      : nhl::touch::Side::Defense;
        }
      }
    }
  }

  // Direct-touch targets from the captured menu fields (specs/ios-menu-nav.md §6).
  targets_.clear();
  if (menu_open_) {
    const auto fields = nhl::lobby_pictures::MenuFrame();
    const auto& L = OverlayRecognizer().layout();
    const float W = L.width, H = L.height;
    if (W > 0 && H > 0 && !fields.empty()) {
      const float scale = std::min(W / 1280.0f, H / 720.0f);
      const float left = (W - 1280.0f * scale) * 0.5f;
      const float top = (H - 720.0f * scale) * 0.5f;
      bool select_teams = false, press_start = false;
      for (const auto& f : fields) {
        const std::string t = Normalize(f.text);
        if (t.empty()) continue;
        if (t.find("press start") != std::string::npos) press_start = true;
        nhl::touch::MenuAction action = nhl::touch::MenuAction::None;
        if (t == "advance") action = nhl::touch::MenuAction::Advance;
        else if (t == "random team") action = nhl::touch::MenuAction::RandomTeam;
        else if (t == "random league") action = nhl::touch::MenuAction::RandomLeague;
        else if (t == "enable custom ai") action = nhl::touch::MenuAction::CustomAI;
        else if (t == "back") action = nhl::touch::MenuAction::Back;
        else if (t == "help") action = nhl::touch::MenuAction::Help;
        if (action == nhl::touch::MenuAction::RandomTeam ||
            action == nhl::touch::MenuAction::RandomLeague) {
          select_teams = true;
        }
        if (action == nhl::touch::MenuAction::None || targets_.size() >= 28) continue;
        const float pad = 6.0f;
        nhl::touch::MenuTarget m;
        m.x = left + f.bx * scale - pad;
        m.y = top + f.by * scale - pad;
        m.w = f.bw * scale + 2 * pad;
        m.h = f.bh * scale + 2 * pad;
        m.action = action;
        targets_.push_back(m);
      }
      const float pic_w = 1280.0f * scale, pic_h = 720.0f * scale;
      if (select_teams && targets_.size() + 2 <= 32) {
        targets_.push_back({left, top, pic_w * 0.42f, pic_h * 0.82f,
                            nhl::touch::MenuAction::SideAway});
        targets_.push_back({left + pic_w * 0.58f, top, pic_w * 0.42f, pic_h * 0.82f,
                            nhl::touch::MenuAction::SideHome});
      }
      if (press_start && targets_.size() < 32) {
        targets_.push_back({left, top, pic_w, pic_h, nhl::touch::MenuAction::PressStart});
      }
    }
  }

  OverlayStatus status;
  status.controller_connected = external_pad_;
  status.controller_name = external_name_;
  status.scheme_skill_stick = scheme_skill_stick_;
  SetOverlayStatus(status);
}

void TouchPad::StepSide(int64_t now_ms) {
  auto& rec = OverlayRecognizer();
  const int req = rec.TakeSideRequest();
  if (req) {
    side_target_ = req;
    side_steps_ = 0;
    next_side_step_ms_ = now_ms;
  }
  if (!side_target_ || now_ms < next_side_step_ms_) return;
  const int current = nhl::online::ControllerSide(0);  // 0 home, 1 away, 2 neutral
  const int want = side_target_ == 1 ? 1 : 0;
  if (current == want || side_steps_ >= 4) {
    side_target_ = 0;
    return;
  }
  rec.PulseDpad(want == 1 ? nhl::touch::kDirLeft : nhl::touch::kDirRight, now_ms);
  ++side_steps_;
  next_side_step_ms_ = now_ms + 260;
}

void TouchPad::WritePad(const nhl::touch::PadOutput& out) {
  if (!pad_open_ || !pad_.get()) {
    previous_ = out;
    return;
  }
  SDL_Joystick* j = pad_.get();
  if (out.left_x != previous_.left_x)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, out.left_x);
  if (out.left_y != previous_.left_y)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTY, out.left_y);
  if (out.right_x != previous_.right_x)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, out.right_x);
  if (out.right_y != previous_.right_y)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, out.right_y);
  auto trigger = [&](uint32_t bit, SDL_GamepadAxis axis) {
    if ((out.buttons & bit) != (previous_.buttons & bit)) {
      SDL_SetJoystickVirtualAxis(j, axis,
                                 (out.buttons & bit) ? SDL_JOYSTICK_AXIS_MAX : SDL_JOYSTICK_AXIS_MIN);
    }
  };
  trigger(nhl::touch::kLT, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
  trigger(nhl::touch::kRT, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
  static const struct {
    uint32_t bit;
    SDL_GamepadButton button;
  } kButtons[] = {
      {nhl::touch::kA, SDL_GAMEPAD_BUTTON_SOUTH},
      {nhl::touch::kB, SDL_GAMEPAD_BUTTON_EAST},
      {nhl::touch::kX, SDL_GAMEPAD_BUTTON_WEST},
      {nhl::touch::kY, SDL_GAMEPAD_BUTTON_NORTH},
      {nhl::touch::kLB, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
      {nhl::touch::kRB, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
      {nhl::touch::kLS, SDL_GAMEPAD_BUTTON_LEFT_STICK},
      {nhl::touch::kRS, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
      {nhl::touch::kStart, SDL_GAMEPAD_BUTTON_START},
      {nhl::touch::kBack, SDL_GAMEPAD_BUTTON_BACK},
      {nhl::touch::kDpadUp, SDL_GAMEPAD_BUTTON_DPAD_UP},
      {nhl::touch::kDpadDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
      {nhl::touch::kDpadLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
      {nhl::touch::kDpadRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
  };
  for (const auto& b : kButtons) {
    if ((out.buttons & b.bit) != (previous_.buttons & b.bit)) {
      SDL_SetJoystickVirtualButton(j, b.button, (out.buttons & b.bit) != 0);
    }
  }
  previous_ = out;
}

}  // namespace nhl::ios
