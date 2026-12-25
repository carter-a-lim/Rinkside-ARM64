# Spectating in the game's own front end

Branch `exp/spectate-ui`. The spectator itself (contract C8/C9, `online/client/observer*`) is
the core's; this is what the player sees. Players watch only from inside their running game:
from the game browser, or by the website's Watch, which makes the open game join by itself
(contract C10, [spectating.md](spectating-design.md)). **Nothing here has run.** Every item marked
HYPOTHESIS is listed again under "To check"; the combined run order is in
[spectating-test-plan.md](spectating-test-plan.md).

## What a player sees

| Where | What | Patched movie |
|---|---|---|
| Game browser (Community > Lobby > a room > Y *View Sessions*, and the custom-match search) | A match in progress shows **In Progress** (or **In Progress - N Watching**) in the column that shows FULL / PRIVATE SESSION, without the quality slider. A on it reads **Spectate** in the legend and joins it. | `fe/ion/online/screens/matchmaking/gamebrowser.big` |
| Under the scorebug, while spectating | **SPECTATING  LIVE** (or **SPECTATING  Catching up...**) in the scorebug's font, and under it the controls: *LB/RB Camera, Y Next Player, START Menu*. | `fe/ion/game/overlays/overlay_0.big`, `overlay_27.big` |
| START while spectating | The game's pause menu with **Resume**, **Camera** (Broadcast, Follow Puck, Follow Player; Next / Previous Player while following one) and **Stop Spectating** (Yes/No confirm). The menu's own other items are hidden. | `fe/ion/game/menus/onlinepauselimited.big`, `offlinepause.big` |
| A player's pause menu | A greyed **N Watching** as the last item, only when N > 0. | same two menus |
| Website *Watch* while in the menus | The game's own popup **Joining match to spectate...** while the join is pending; its message popup if the join fails. | `fe/ion/external/ion_online/main/zoneonlinemain.big` |

No status text mentions a delay: spectating is as live as the stream (the server uses 0 s).

### Why no "Watch Live Games" menu item

The game browser is the game's list of joinable sessions and is already one A press away
from every lobby room (Y *View Sessions*) and from the custom-match search. A separate
top-level entry would need a new search context: the browser lists whatever the
Matchmaker's search criteria return, and neither the game nor Blaze has a "live games"
criterion. Adding one means a server change and a new screen flow, so it is left out.

## How it works

### Movies (`online/client/spectating/spectate_ui_assets.inc`, included by `shared/frontend/branding_assets.cpp`)

When building the generated overlay, `PrepareAssets` calls `PrepareSpectateAssets`
to write the patched movies. On **every** launch, including cache hits, it also
calls `LoadSpectateStateBase` after the platform-specific cache lock handling.
Both the Windows loose-tree device and the Mac `ResourceOverlay` need this
in-memory template. Without it the files still open, but the game reads the
idle state from disk and a late join can stay blank while the stream fills.

Each patch
**appends one ActionScript block** to an `Apt Data:1:7` movie and changes no existing
code: the root frame's item list is copied to the end of the file with a new Action item
added, and the block wraps the screen's own methods the way ActionScript 2 overrides them
(keep the old method under a new name, install one that handles the spectating case and
calls the old one). New strings go into new constant-file records. The block's
ActionScript is written out in comments above each `With...` function.

- `AptFile`: the movie's data and constant files; `Record`, `AddAction`, `Finish`.
- `Script` (an `Asm`): its own ConstantPool, `DefineFunction2` literals with their
  argument lists, and the constant pushes and calls the scripts use.
- Each movie is checked for the names its script uses before it is patched; on any
  error the stock movie is served and `[spectate-ui] ... left stock: <why>` is logged.
- `NHL_SPECTATE_UI=0` serves the stock movies.

### Host link (`online/client/spectating/spectate_ui.cpp`)

The Apt side cannot call the host, and the host cannot write Apt variables. They talk
through file opens. Windows uses `LooseTreeDevice` and Mac uses the read overlay
in `shared/app/macos/main.cpp`.

- **State.** The scorebug (in an online match) and the online zone (in the menus) load
  `game/rinkside/rsstate.swf` into a fresh empty clip every second. The file system hands the
  open of `fe\ion\game\rinkside\rsstate.big` to `spectate_ui::ServeAsset`, which serves a
  movie whose one action is `_global.rsSpec = {on, catching, watchers, cam, pending,
  failed, go}` from the C9 API: `Active()`, `CatchingUp()`, `WatchersOnThisGame()`,
  `CameraPreset()`, `RemoteSpectatePending()`, `GoToMatch()`. `failed` is true once after a
  pending Watch join ends without spectating. `go` is true for a spectator that joined a
  match in progress once Blaze sets `RSGO` and `midjoin::SetupChecked()` allows
  the transition. The online zone then calls
  `NPlayerStrategy.StartGame()` once, as position lock does at kickoff, so it skips the
  lobby screens for the loading screen. Every state's movie is the same size as the file
  on disk.
- **Commands.** The spectator menu loads `game/rinkside/rscmd_<name>.swf`; the open is the
  command: `cam0`..`cam2` → `SetCameraPreset`, `next` / `prev` → `NextFollowPlayer(±1)`,
  `leave` → `RequestLeave()`. Ignored (and logged) when not spectating. The files are
  inert movies.

Off when there is nothing to show: the game browser changes only rows with `RSLIVE="1"`
(set only by a spectate-capable Blaze); the tag, the spectator items and the watchers line
show only when `rsSpec` says so, which needs a spectating role or `RSWCH`; offline the
scorebug does not poll (`_global.isOnline()`). The match scorebug (overlay_0) is the
exception: it polls in every match, for the update notice below.

### Update notice on the scorebug (verified, run `native-1`)

In a match the update notice ("Update ready: Finish your match, then restart RinkSide.") shows
in the scorebug's own drop-down message, the band the game drops under the clock for its
messages (overlay_0 `cOverlay.updateClockMessage(text, "1")`, what the game's overlay update
category 7 calls; `"0"` puts it away, restoring a power-play panel if one was up).

- **Trigger.** overlay_0 loads the state as `rshud.big` (not `rsstate.big`); the state
  carries `nid` (grows with each new notice text, 0 for none) and `notice` (title: text, a
  fixed 192-byte NUL-padded record so the movie keeps its size). Each second, a new `nid`
  shows once, when the scorebug is up (`!m_isHidden`) and not showing a message of the
  game's own (`mPanelState != 2`); it is put away 15 s later only if the band still holds
  our text. The show loads `rscmd_notice.big`, which logs `[native-notice] scorebug shows
  notice <id>: <text>`.
- **Fit.** The band holds ~50 characters; longer text scrolls once, as the game's own long
  messages do, and ends showing its tail.
- **Overlay card.** `spectate_ui::HudShowsNotices()` is true while overlay_0 polled in the
  last 3 s; the card then stays away for that text. It still shows in the menus (where
  the ticker also carries Blaze's drain message), under the shootout scorebug (overlay_27,
  which has no drop-down message) and wherever no overlay_0 is loaded.
- **Determinism.** Only the scorebug's movie clips change. The two copies showed the notice
  a second apart and stayed identical from kickoff (`runs\native-1\digest_p1_p2.txt`;
  [sync-check] 0 differed).

### Texts (`tools/content/spectate_texts.py`)

The keys are added to every `fe/loc/nhl_*.db` by `tools/content/roster_default.py` (the same path
as the menu patches' texts), English everywhere. Without the text pack installed the keys
themselves show.

## To check (HYPOTHESIS, first run)

1. **Movie loads reopen the file.** FALSE as first built, fixed (2026-11-05). Apt keeps
   loaded movies in a list by name, and loadMovie (sub_82497A98) reuses a listed one; a
   movie leaves the list only when its last clip lets go, and that release comes after the
   next load has found it again. So rsstate.big was opened once a launch (the state never
   updated) and each rscmd_* once. `online/client/spectating/spectate_ui.cpp` hooks the cache searches so names
   with `rinkside/rs` miss. Measured in the menus: one rsstate open a second, and one such
   entry in the list after 60 s. ServeAsset runs before the `NHL_LOG_ASSET_OPENS` log,
   so that log never shows these files. `NHL_APT_TRACE=1` logs the menus' own `trace()`
   lines as `[apt] ...` (screen changes, OSDK events, NPlayerStrategy), which is how the
   go-to-match path was followed.
2. **URL mapping:** `game/rinkside/rsstate.swf` → `fe\ion\game\rinkside\rsstate.big` (as
   `game/asFiles/pods/DraftManager.swf` → `fe/ion/game/asfiles/pods/draftmanager.big`).
3. **Appended blocks run:** the Apt loader follows the new frame item list and runs an
   Action item appended after the root frame's InitActions. Pointers in the appended block
   are file offsets like the movie's own.
4. **Game browser:** a live match's `GetAttribute("RSLIVE")` returns the list entry's
   attribute; `JoinSessionByIndex_Async` sends the stock JoinGame for an IN_GAME session
   (no client-side refusal). The first help item is A when `canJoinSession` is true.
5. **Scorebug:** overlay_0 (or 27) is the online scorebug; `createTextField` with
   `new TextFormat("EA HelveticaNeue Con Bold", 16)` renders in the HUD font; the tag sits
   under `bg` (overlay_0) or `mcClockText` (overlay_27).
6. **Pause menu:** START on the spectator opens `onlinepauselimited` or `offlinepause`
   locally (the input record never leaves the observer); `isHidden` works for root items (appended items must carry their fields when pushed: the
   engine read the menu before the patch block runs, see `WithSpectatorMenu`);
   an item name that is not a key ("3 Watching") is shown as is; `MenuCallback("Resume")`
   closes the menu; `gStdPopup.showByObj` without `callbackFunction1` keeps the menu.
7. **Stop Spectating:** after `RequestLeave()` the stock end-of-match flow (core) takes the
   copy back to the menus.
8. **Watch popup:** `zoneonlinemain` is loaded during the online menus; a popup with
   `nButtons: 0` shows as the game's wait popup and `deletePopup` closes it.
9. Movies the game keeps loaded from before the role switched on are not reloaded: if the
   pause menu or scorebug is loaded once per session, the items still work (they read
   `rsSpec` when shown), but check that the scorebug's interval starts in online matches.

## Order of runs and screenshots

1. Launch once; check the log for six `[spectate-ui] ... patched` lines, then
   `python tools/re/check_spectate_assets.py <generated overlay root>`.
2. Online, no spectators: open the pause menu → no "Watching" line (screenshot). Game browser
   with no live game → unchanged rows.
3. Two players in a relay Team Play match; a third copy: Community > Lobby > Team Play
   Lobby > Y View Sessions → row "In Progress", legend "A Spectate" (screenshot).
4. Press A: the copy joins and loads; scorebug tag "SPECTATING  Catching up..." then
   "SPECTATING  LIVE" (screenshots), with the controls line.
5. START on the spectator: Resume / Camera / Stop Spectating (screenshot); Camera >
   Follow Puck, Follow Player, Next Player (screenshots of the camera after each).
6. A player opens the pause menu: "1 Watching" (screenshot).
7. Spectator: Stop Spectating > Yes → back to the menus (screenshots of each screen).
8. From the menus, press Watch on the website: "Joining match to spectate..." popup, then
   the same screens as step 4; with a finished match id: the failure popup.
