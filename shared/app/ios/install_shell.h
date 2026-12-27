// iOS app shell: the pre-game install flow. The game data (about 24 GB) is
// installed from a raw .iso or an extracted game folder picked in Files, or
// copied into the app's Documents folder (UIFileSharingEnabled).
// Implemented in shared/app/ios/install_shell.mm.
#pragma once

namespace nhl::ios {

// Sets the app/profile and title-root environment before the ReXGlue app
// creates its SDL window. The title-root directory may not exist yet while
// the installer is on screen.
void PrepareInstallEnvironment();

// Returns true when the game data is installed and the environment is ready
// for the engine to start. Otherwise presents (or continues presenting) the
// native install screen and returns false immediately. The caller must keep
// driving its regular frame loop while this is false; blocking UIKit's launch
// callback causes iOS to kill the application watchdog.
bool RunInstallShellIfNeeded();

}  // namespace nhl::ios
