# RinkSide Launcher for Apple Silicon

This branch runs the Tauri launcher, Rust installer and Metal game natively on
Apple Silicon with macOS 15 or later. The local build uses the same community
service, accounts, friends and game tickets as RinkSide on Windows.

## Install and play

1. Open **RinkSide Launcher**. A new player starts on **Install**.
2. Under **Your game disc**, click **Browse** and select your own raw Xbox 360
   NHL Legacy ISO. Under **Install location**, choose an empty folder on a
   drive with at least 24 GB free.
3. Click **Install**. Keep the app open while it checks the disc, copies the
   files and unpacks the archives. The launcher saves the location after
   success, opens **Play** and checks for new rosters. The ISO stays unchanged.
4. Choose **Play offline** or sign into RinkSide to play online. For online
   play use the current roster. Classic rosters are for offline play.

On first start, the launcher can link the standalone Mac game's saved folder.
It creates its own mod directory and leaves the original game data in place.
Keep the source drive connected. For a separate installation, use **Install**
and choose another empty destination. To select an existing installation, put
the parent of the `game` directory in **Install location** and click
**Use that folder**. It must contain the disc files and unpacked database.
An interrupted installation has a `.nhl-legacy-install.incomplete` marker.
Retry in an empty folder.

## Graphics

Open **Settings → Graphics** after installing the game. Changes apply on
the next launch through RinkSide Launcher. Choose windowed, borderless or
native fullscreen display, set V-Sync and pick a frame cap for offline and RinkSide online play.
Direct Play keeps its own timing.

**Graphics engine** appears on macOS 26 or later when the launcher includes
[Native Metal 4 Direct (New)](../../documentation/macos.md#native-metal-4-direct).
Native Metal stays the default and runs on supported Macs from macOS 15.
Both use the same installation. Restart the game to switch. Allow extra time
for shader compilation on first launch. Both renderers support **F1 → Four officials**
for two referees and two linesmen, including in online play.
Metal 4 Direct can still show lighting changes and pauses during the intro and replays.

**Render resolution** selects 720p or 1440p. Metal 4 Direct also offers 1080p.
**Upscaling** controls how
the picture fits a larger display. For native 1440p select **1440p** and
**1:1 (borders)** on a screen large enough to fit it. A smaller window
shrinks the image. For smoother play start with 720p and System fit.
See [Mac graphics settings](../../documentation/macos.md#graphics) for
Retina window sizes and the difference between rendering and output.

In the game, press **F1** (or **Fn-F1**), **⌘,** or **View/Back + RB** to
open [Performance](../../documentation/macos.md#in-game-performance).
The game keeps running. Use the arrows and Return or the D-pad and A to
adjust the crowd or effects. Choose **Restore full quality** to return to
the defaults. Press Esc or B to close. Changes carry over to online play.

## In-game friends and chat

Add each other under **Friends** in the launcher and both choose **Play Online**.
Create a session in **Online Versus → Play a Friend** before inviting.
Use Xbox button names for the controller shortcuts below.

| Action | Controller | Keyboard |
|---|---|---|
| Open friends | Click the left stick at team selection, or hold View/Back and press Y in menus | ⌘I or F5 |
| Choose a friend | D-pad or left stick, LB/RB to page | ↑/↓ or Page Up/Down |
| Invite or accept | A | Return |
| Refresh friends | X | R |
| Decline or close | B | Esc |
| Open chat | Hold View/Back and press X | Return by default, configurable in Controller Settings → Keyboard settings. T also works in menus with the default layout. |
| Switch Game / Global | LB or RB | Tab |
| Type | D-pad or left stick, A to type, X to delete, Y for space | Type normally, Backspace to delete, ⌘V to paste |
| Send | Menu/Start | Return |
| Browse live lobbies | D-pad after opening | F2, then ↑/↓ |
| Hide or show chat notifications | | F6 |

On Mac keyboards use Fn with function keys if needed. A game invitation
during live play leaves the controller with the game. Use **F3** to accept
or **F4** to decline. League invitations are informational.

**Global** is public to signed-in players and closes during a match.
**Game** is for your online session. Check the highlighted room before
sending. Switching rooms or closing chat discards the draft. Chat uses
the shared 96-byte limit and word filter. Vote commands are unavailable on Mac.

The launcher stores its own session and configuration in
`~/Library/Application Support/RinkSide Launcher`. Sign-in and game ticket
requests to the community service include the same hashed device identifier
as the standalone Mac client. A private pipe carries the session to the
native entry point. Only the game ticket goes to the game process. The
helper handles authenticated chat requests and [live score reports](../../documentation/macos.md#live-scores-and-player-positions) in the background.

The bundled game and standalone app share [player profiles](../../documentation/macos.md#player-profiles).
Your favorite team and in-game controls are saved separately for offline play
and for each online account. Use the standalone app for private servers.

## Updates

The launcher synchronizes rosters and picture packs separately from the app.
Local builds check compatibility and require a rebuild for new executables.
Only a distribution build with the signed Mac updater offers **Update
automatically** in **Settings**. It checks at startup and periodically,
downloads signed updates and lets you finish playing before restarting.
Use **Check for updates** to check manually. The launcher, installer and
game update together. Keep your separate installation and saves in place.

## Build locally

Use Apple Silicon, Xcode with command line tools, Rust 1.92 or newer and a
matching [native game build](../../documentation/macos.md) from this checkout.
The full Mac build includes the launcher. To test and repackage only the launcher
from the repository root, run

```sh
cd launcher
cargo test --locked -p rinkside-core -p nhl-legacy-builder -p rinkside
bash build-macos.sh
```

The script checks the game signature, architecture and release, builds the
launcher and installer and prints the locally signed app path. Copy that app
to Applications. Keep the app local. It embeds your own game build.
The source tree contains no disc or game binary.

For a clean UI test, run the built launcher's `Contents/MacOS/rinkside` with
`RINKSIDE_CONFIG_DIR` pointing at an empty test directory. Follow the Install
steps above and confirm **Play offline** starts the Metal game. Check that a
second launch remembers the installation. Test invitations in both directions
with a Windows player on the same release before claiming cross-platform play.
