// iOS app-side touch overlay: the UIKit view, the RinkSide panel and the
// process-wide gesture recogniser (shared/input/touch_controls.h).
// Implemented in shared/app/ios/touch_overlay.mm. All calls are on the main
// (game) thread.
#pragma once

#include <cstdint>
#include <string>

#include "shared/input/touch_controls.h"

namespace nhl::ios {

struct OverlayStatus {
  bool controller_connected = false;
  bool scheme_skill_stick = true;
  int fps = 0;
  std::string controller_name;
};

// Game state from TouchPad::Update (once a frame).
void SetOverlayMode(nhl::touch::Mode mode);
void SetOverlayScheme(nhl::touch::Scheme scheme);
void SetOverlaySide(nhl::touch::Side side);
void SetOverlayMenuTargets(const nhl::touch::MenuTarget* targets, int count);
void SetOverlayStatus(const OverlayStatus& status);
nhl::touch::PadOutput ReadOverlayPad(int64_t now_ms);
void ReleaseOverlay(int64_t now_ms);

// Called from nhl::social::Tick every frame: attaches the views, ticks the
// recogniser, redraws on state change, updates the panel and idle timer.
void TickOverlay(int fps);

// RinkSide panel (blocks game input through nhl::social::Capturing()).
bool OverlayPanelOpen();
void OpenOverlayPanel();
void CloseOverlayPanel();

// App lifecycle (background / foreground).
void SetOverlayAppActive(bool active);
bool OverlayAppActive();
bool TakeOverlayBackgroundPause();

nhl::touch::Settings OverlaySettings();
void SetOverlaySettings(const nhl::touch::Settings& settings);
nhl::touch::Recognizer& OverlayRecognizer();

}  // namespace nhl::ios
