// iOS app shell: the pre-game install flow. The game data (about 24 GB) is
// installed from a raw .iso or an extracted game folder picked in Files, or
// copied into the app's Documents folder (UIFileSharingEnabled).
// Implemented in shared/app/ios/install_shell.mm.
#pragma once

namespace nhl::ios {

// Returns true when the game data is installed and the environment is ready
// for the engine to start. Otherwise shows the install screen and runs the
// install flow until the game data is ready. Sets the Mac launcher's
// environment defaults and REX_* settings for the installed game before
// returning true.
bool RunInstallShellIfNeeded();

}  // namespace nhl::ios
