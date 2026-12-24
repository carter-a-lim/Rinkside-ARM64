// iOS has no AppKit social overlay yet (M1): the macOS overlay in
// shared/app/macos/social.mm is an NSView over SDL's window. The game code
// still calls these hooks, so they report an idle, uncaptured overlay.
#include "shared/app/macos/social.h"
#include "online/client/match/attention.h"

namespace nhl::social {
void Tick(int) {}
bool Capturing() {
  return false;
}
bool PushToTalkHeld() {
  return false;
}
}  // namespace nhl::social

namespace nhl::attention {
void Request(const char*) {}
}  // namespace nhl::attention
