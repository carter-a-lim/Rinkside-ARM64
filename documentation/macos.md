# RinkSide for Apple Silicon

This experimental build translates the supported NHL Legacy Xbox 360 executable to
ARM64 and renders through Metal. It uses a small Finder launcher and the same
RinkSide offline league, player type, career, language, mod and camera code as
the PC client. The port is intended for local builds.

The Mac bundle carries the same numbered logo resources as the Windows client.
Core Graphics decodes and scales the artwork. RinkSide's shared frontend code
generates the boot splash, PRESS START title, menu and broadcast graphics and
hides the EA intro. The game uses a local cache under `cache/generated` in
its profile. Source files in the installation stay unchanged. The shared
arena code redraws board, ice and other arena textures as the game opens them.

The Mac target uses the same hybrid icing decision and goalie interference
rule as the PC build. CMake runs the shared goalie interference generator on
the Metal SDK output, which uses different register and SIMD helpers. The
generator checks the original instruction before inserting the rule. Keep the
Windows generated file intact when rebuilding on Mac.

## Friends and invitations

Sign in through **Play Online**. Both players need to be friends on RinkSide
and signed into the game. Open **Online Versus → Play a Friend**, create a
session, then press **Command-I** or **F5**.
Click the left stick at team selection to open the same list. Choose a
friend and press A to invite. X refreshes the list. The recipient presses
A to accept or B to decline. During a match, use F3 or F4 so gameplay
buttons cannot answer a request. See [all social controls](../launcher/macos/README.md#in-game-friends-and-chat).
Invitation delivery and joining use the same game tunnel as on Windows.

Choose **Custom Roster** with left and right in the **Play a Friend** settings or private
Team Play creation settings with **Use EASHL Player** off. It defaults to Off. Guests accept
from the main menu. A missing roster downloads directly from the host and opens the regular
save list. Create or overwrite a slot, edit the suggested name and back out to join, or
back out without saving. A matching save skips both steps on future invites. Starting
stays locked until all accepted guests finish loading. See
[Private roster saves](online/client-online.md#private-roster-saves) for requirements and troubleshooting.

To reproduce locally, use the two-account private setup below. Add the
accounts as friends on that server first. Leave player two at the main
menu. Expect one friend in each `XFriendsCreateEnumerator` trace, then
`delivered` on the host and `XInviteGetAcceptedInfo` on the guest after
acceptance. Verify both players on the same team selection screen and
two mesh connections for the same game in Blaze. These steps passed
on two Mac clients. A public Windows opponent is still unverified.

For a repeatable controller check with no network connection, run this
from the repository root. The rig uses the in-memory echo mode, creates
a fresh profile under `out/evidence` and verifies the edited message,
its reply and the overlay closing.

```sh
python3 tools/e2e/macos_social.py --app out/macos/RinkSide.app --game out/game
```

## Launcher integration

The [Rust launcher in this checkout](../launcher/macos/README.md)
packages a matching local build of this app as a helper. It supplies
`RINKSIDE_GAME` and starts the helper with `--launcher-session`. Standard
input is empty for offline play or carries a JSON object containing the
release, community URL, profile identifiers, game ticket and account
token. Keep that pipe private. The token stays in the Swift helper. It opens
an anonymous socket pair for the game's standard input. This carries chat,
lobby summaries and requests from the shared account client. The helper
allows specific methods and routes on the configured community service.
Profile, match, friend and spectator requests use the same connection.
The game gets the short-lived game ticket. The helper validates the disc
and release and uses the same profile roots as a standalone launch.

## Build

Use a dedicated checkout on Apple Silicon with Xcode, CMake 3.25 or newer, Ninja,
Git, Python 3 and Rust 1.92 or newer. The deployment target is macOS 15. The SDK and compiler must
support C++23. The SDK builds its own SDL and audio dependencies.
The Mac build script downloads the pinned libusb 1.0.29 source archive on first
use, verifies its SHA-256 and builds an ARM64 dylib for SDL. The game includes
that library and its license. Players do not need Homebrew or a separate USB driver.

1. Use your own supported disc and an existing extracted RinkSide installation.
   Its game folder should contain `default.xex`, the original archives and
   `_compiled/db/nhlng.db`. Keep game data outside the checkout. From the repository
   root, link that folder into the ignored build directory.

   ```bash
   mkdir -p out
   ln -s "/absolute/path/to/game" out/game
   ```

2. Set `METAL_TOOLS` to a directory with these local build dependencies. Use ARM64
   or universal libraries. The converter's headers and library should match.

   | Path under METAL_TOOLS | Source |
   |---|---|
   | `converter/include/metal_irconverter.h` and companion headers | Apple Metal Shader Converter |
   | `converter/lib/libmetalirconverter.dylib` | Apple Metal Shader Converter |
   | `dxc/dxc/Support/WinAdapter.h` | DirectXShaderCompiler include tree |
   | `lib/libdxilconv.dylib` | DirectXShaderCompiler's macOS dxilconv target |

3. Pick an empty path for the SDK. The setup script checks out the
   [Metal revision](https://github.com/rexglue/rexglue-sdk/commit/f5a34069d3f0daeb2c7fa5a075a1e0a361ede149)
   from [ReXGlue PR 634](https://github.com/rexglue/rexglue-sdk/pull/634),
   initializes its submodules and applies the Mac patches. Keep the checkout
   separate from the Windows SDK. For an existing Mac checkout, rerun
   `tools/build/macos/prepare-sdk.sh` before building to install the
   Metal draw entry point in `rexglue-metal-officials.patch`.

   ```bash
   export METAL_TOOLS="/absolute/path/to/metal"
   export REXSDK_DIR="$PWD/out/rexglue-metal"
   tools/build/macos/prepare-sdk.sh
   tools/build/macos/build.sh
   # Open the RinkSide Launcher.app printed by the build.
   ```

   The usual local build automatically bundles both Native Metal and
   [Native Metal 4 Direct](#native-metal-4-direct) with a macOS 26 or newer
   SDK. Older SDKs produce a Native Metal launcher. Check the `Bundled` line
   in the build log before distributing an update.

   The first build generates hundreds of C++ files, then configures CMake again to include them. Use `NHL_BUILD_JOBS=4` to
   limit compiler parallelism. Subsequent builds reuse the SDK and generated
   sources. The app is signed locally with an ad hoc signature. Never upload
   the app, a disc image, generated sources, converter libraries or player data.

### Native Metal 4 Direct

This experimental renderer uses the [Direct command reader](renderer-direct.md),
game shader inventory and texture decoder. Building it requires the macOS 26
SDK or newer. Check with `xcrun --sdk macosx --show-sdk-version`.
[Apple lists Xcode 26.3](https://developer.apple.com/xcode/system-requirements)
as compatible with macOS 15.6 and including the macOS 26.2 SDK. Running
the helper or GPU check requires macOS 26 or newer and a Metal 4 GPU.

The first build downloads pinned glslang and SPIRV-Cross archives, verifies
their SHA-256 hashes, builds static libraries under `out/metal4` and bundles
their licenses. Subsequent builds reuse these files. For offline builds with
both libraries installed under one prefix, set `RINKSIDE_METAL4_PREFIX`
to the directory containing `include` and `lib`.

To exercise the GPU without building the game or installing ReXGlue, use the
game link from step 1 and run `tools/e2e/macos_metal4.sh`. It also accepts
a path to the game's `_compiled/shaders` directory as its first argument.
See `out/metal4/linked.txt` for linked libraries and `out/metal4/validation.log`
for the GPU, pipeline counts and pixel results.

The shader compiler uses GLSL and SPIR-V as intermediate formats, then emits
Metal Shading Language 4.0. Native Metal 4 handles pipeline creation,
resource binding and submission. The check links every listed pipeline and
revisits it in the same process. This checks in-memory reuse only. Metal API
validation runs during both the compilation and GPU readback checks.

The [offscreen check](../shared/renderer/direct/metal4/README.md) sends
constructed packets with the game's screen shaders. It exercises clip-space
triangles, 16-bit and 32-bit indices, color masks and tiled RGBA8 textures
on single-sample targets. It also drives the live renderer without a game
window, switching from resolved depth to streaming color textures over
eight frames each at 720p, 1080p and 1440p. It verifies every pixel after the presenter queue
has consumed the frames. Game-specific lighting and video cadence still
require match testing.

The live backend shares guest geometry handling
with Direct, uses native Metal 4 command buffers and argument tables for
draws, depth and stencil, texture copies and multisample resolves, then
applies the guest gamma ramp into the existing Metal presenter. It needs
no Vulkan loader or driver. Two frame slots isolate CPU updates while a
shared event orders the
presenter after the corresponding render. CPU equipment readbacks still
wait for completion. Startup prepares known pipelines from
local game data and can take longer on a cold shader cache. The current
inventory covers 315 shared pipelines and 64 additional Metal 4 pipelines
from gameplay including Winter Classic and the PWHL pre-game presentation. The latter cover snow, glass,
crowd, arena lighting, player effects including hair, and post-processing
seen during stoppages. This moves first-use work to startup at all three resolutions.
Clear, copy and resolve helpers also compile at startup.

To refresh the Metal 4 supplement, run
`python3 tools/build/known_pipelines.py out/game /path/to/metal4-1440-v1.bin --metal4-extra`.
Use a clean-exit recording made with the current build so it includes the
existing inventory. Pass additional recordings together if needed. Only
commit the generated `metal4/extra_pipelines.inc` metadata. Game programs
stay local. Each program must match its recorded hash after reconstruction.
A vertex pass can also move one remaining interpolator to another slot
after dropping unused outputs. The supplement records its byte offset and
destination slot. No shader instructions are stored.
Check `metal4_check out/game/_compiled/shaders` for a complete inventory,
successful linking and reuse on the second pass.

At startup Metal 4 also specializes opaque multisampled draws so hidden
pixels can be rejected before shading. The general pipeline still handles
alpha tests, sample masks, shader kills and depth output. A newly encountered
draw uses the general path until the next warmup. Preparing both variants
can increase the first launch time.

For full-size color targets that previously ended in a whole-image copy,
Metal can resolve the samples as the pass ends. The destination is a spare
texture until the actual copy matches. Partial color copies of two-sample targets can resolve just the changed
rectangle with a compute dispatch when the destination permits shader
writes. Other layouts retain the general copy path. The log reports full
and partial fast paths as `inline/swap` and `tiles/swap` respectively.

Full clears use Metal attachment load actions when possible. Resolves
retain untouched tiles and avoid opening an extra source pass unless it
needs initialization or a pending clear. A depth resolve from this frame
takes precedence over stale guest bytes when an overlapping page changes.
Streaming textures reuse allocations only after the GPU finishes reading
them. For linear textures starting at the left edge with a whole number
of 16-byte groups per row, Metal 4 copies the visible row directly into
the upload buffer. It converts guest byte order in the same pass. The
384 × 160 and 384 × 64 RGBA32Float textures used in play take this path.
Cropped rows with a horizontal offset, shorter final groups and tiled
images keep their existing unpacking paths. This work happens before
submission and does not change the frame limiter or number of drawables.

Metal 4 also converts the index buffer for each indexed draw. It picks
the byte order once per draw so Apple Clang can process multiple indices
together. Guest memory can be unaligned. The 16-bit path swaps both modes
1 and 2 and copies modes 0 and 3 unchanged. The 32-bit path keeps all four
byte orders. Each draw still snapshots the current guest bytes into the
same frame allocation, including when the guest reuses an address.

The texture cache sweeps every 120 frames. After 480 unused frames, the
renderer can retain a single-image entry through a cutaway for another
30 seconds, checked at each sweep. These entries share a 96 MiB allocation
budget. Streamed image pairs and resolved pictures keep their earlier
lifetimes. On return, Metal 4 checks the guest base level and mip contents
again before binding the old image. With tracing enabled, `Metal4 texture
return` reports reused images, their allocated bytes and changed images
that required another upload. The byte count measures Metal allocations,
which can differ from the number of source bytes copied.

Player lighting, intro pacing and replay stalls remain under review.

#### Local packaging

Keep the Ninja build tree in `out/macos`. After the first game build, run
`bash launcher/build-macos.sh` from the checkout root to rebuild the launcher
and Metal 4 helper using the existing Native Metal game. The packaging
script refreshes the helper from that game's SDK objects and checks the
game executable against the original before signing. It prints the final
launcher path on stdout and build diagnostics on stderr.

| Build setting | Packaging behavior |
| --- | --- |
| `RINKSIDE_METAL4=auto` (default) | Include both helpers with the standard local game and SDK 26+. An error building Metal 4 stops packaging. |
| `RINKSIDE_METAL4=1` | Require both helpers, including when packaging on an older SDK or from a standalone bundle. |
| `RINKSIDE_METAL4=0` | Include only Native Metal. |
| `RINKSIDE_METAL4_APP` | Use this matching prebuilt helper instead of rebuilding it, unless disabled with `0`. |

A standalone game copied outside the normal build tree defaults to Native
Metal alone. Supply an absolute path in `RINKSIDE_METAL4_APP` to pair it with
a prebuilt helper. The `RINKSIDE_GAME_ONLY=1` build stops before assembling
the launcher. The same automatic selection applies when subsequently
running `launcher/package-macos.sh` against the standard local game.

Select **Native Metal 4 Direct (New)** in **Settings → Graphics → Graphics engine**.
On macOS 26 or later
the launcher lists the available helpers. Native Metal stays the default
and uses the original macOS 15 bundle. Each choice uses the same game data.
The launcher reads `macos_metal4` only when the bundled Metal 4 helper
is available on macOS 26 or later. Otherwise it hides the selector and uses
Native Metal, including after an update or a move from a newer Mac.
The update feed uses the launcher's macOS 15 minimum. The Metal 4 helper
has its own macOS 26 minimum. An update replaces the entire launcher, so
each release that offers both options must package both game helpers. Confirm
`Live Metal4 Direct ready 720p` in a 720p run.

For an offline CPU vs. CPU comparison, point APP at the printed launcher
path and USER_DIR at a test user folder with the first-run prompts finished.
Run modes `metal` and `metal4` sequentially.

```bash
python3 tools/e2e/macos_direct.py --app "$APP" --game out/game --user "$USER_DIR" --mode metal4 --uncapped
```

The rig uses separate profiles and defaults to a 720p window with V-Sync off.
Use `--borderless` to fill the current desktop and `--vsync` to enable display sync.
Pass `--resolution 1440` for 2560 × 1440 or use `--mode metal4 --resolution 1080`
for 1920 × 1080. The rig checks
the presenter log for the selected resolution. Pass `--watch-intro` to
play the full pre-faceoff presentation without the usual skip input. The
pre-faceoff measurement includes scene loading from the loading screen
exit to the first live frame. The other samples start with live play. The rig reports the
number of frames over 25 ms per minute separately for live play and
stoppages. Compare runs at the same cap. A 30 FPS cap already has a
33.3 ms frame interval. Stoppages include replays and other breaks in play.
For the PWHL scorebug, use `--pwhl` with a combined roster and a profile
that opens both team pickers on NHL. The rig selects the PWHL for both
teams and checks the rules log. Captures show the guest image before
display scanout. A split visible only on the monitor can still occur with
V-Sync off, even with an FPS cap equal to the display refresh rate.

For the outdoor arena, add `--winter-classic --watch-intro`. The rig
selects Washington at Pittsburgh in 2011 and checks the historical
team ID and both CPU assignments. The rig allows at least 24 seconds
from the first logged frame before starting the Winter Classic menu
sequence. Uncapped startup can reach the frame threshold while the
logos are still playing. Allow about 100 seconds for the full presentation
before puck drop. Use a fresh test profile to check
for new `DirectTime` pipeline entries in the log. The report measures
guest frame times separately from Metal display timestamps.
Use `--fps 60` to test the 60 FPS cap. Omitting both `--fps` and
`--uncapped` selects 120 FPS. For visual checks run separately with
`MTL_DEBUG_LAYER=1` and `--capture 2000,4000,6000,8000`. Inspect the
printed profile directory for frames and the timing report.

The live Metal 4 backend preserves invariant vertex positions across passes
that test for equal depth. When a vertex range changes after a draw has used
it, later draws can use a separate copy until that submission finishes.
Look for `Metal4 protected` messages with `RINKSIDE_DIRECT_TIMES=1`.
The same option records pipeline preparation times for new draws. Times
include translation, library compilation and linking on the GPU worker.
Ordinary Metal 4 launches log a summary every five seconds. Look for
`Metal4 1440p swaps/s`, `Metal4 1080p swaps/s` or `Metal4 720p swaps/s` in the game log. This
counts guest swaps, including menus. Each sample includes the worst
interval, intervals over 50 ms, draw load, optimized draws and resolves,
total pipeline preparation time, average CPU wait for frame resources,
thermal state and Low Power Mode. A thermal state is a point sample.

With tracing enabled, the `Metal4 work` lines report CPU time waiting for the GPU, transferring
equipment back to guest memory and uploading textures in microseconds.
The timings cover separate operations and do not measure video decoding.
A long frame alone cannot identify which operation stalled.

On clean exit the renderer saves newly observed pipeline descriptions and
the local guest programs in `direct_shaders/metal4-720-v1.bin` or its
1080p or 1440p equivalent under the profile or settings root. The next launch adds
these to the verified game list. This is a local warmup inventory. Metal
still builds the pipeline states at launch. Use `--repeat` to run twice
in the same isolated profile and compare `Metal4 inventory` lines.
Use `--metal4-profile PATH` to seed just the matching resolution's
inventory from a prior rig profile with additional pipelines.

## Fork checks

The **Mac checks** workflow runs on Apple Silicon without signing credentials
or game files. It compiles the launcher and installer, runs Rust tests and
rehearses a whole-app update. It does not launch the programs or upload artifacts.
To repeat the packaging check locally in a clean checkout from the repository root:

```bash
export RINKSIDE_SPARKLE_DIR="$PWD/out/sparkle"
bash tools/release/macos/sparkle.sh
(cd launcher && cargo build --locked -p rinkside -p nhl-legacy-builder)
bash tools/e2e/macos_release_guards.sh
bash tools/e2e/macos_release.sh "${CARGO_TARGET_DIR:-$PWD/launcher/target}/debug"
unset RINKSIDE_SPARKLE_DIR
```

The rehearsal stamps a temporary copy, bundles two stand-in helpers, creates a
throwaway key and checks a signed XML feed and ZIP on disk. It verifies the
restored bundle, the macOS 15 feed minimum and the separate macOS 26 helper.
It rejects a key mismatch and changed bytes. The only update
host in the fixture is `updates.invalid`. An optional second argument is an
absolute path to a local game app to test a release with just Native Metal. Never
supply private inputs to pull request jobs. See the [Mac release handoff](macos-release.md) for upstream setup.

## Play

Choose **Install** in RinkSide Launcher to install from a supported ISO,
or select a completed installation. **Play** starts the bundled Mac game.
The launcher and native installer are built from the same checkout as the
game. Use `RINKSIDE_GAME_ONLY=1` for a standalone development build.

### In-game performance

Press **F1** (Fn-F1 on some Mac keyboards), **Command-comma**, or hold
**View/Back** and press **RB**. This opens a panel over the game in both
offline and RinkSide online play. The match continues while the panel is
open. The counter measures submitted game frames. The thermal state is a
system-wide indication from macOS, not a temperature or GPU utilization reading.

Use the D-pad, left stick, arrow keys or mouse. Press **A** or **Return**
to cycle the crowd between Full, Empty seats and Off. Empty seats keeps the
seats visible. Off hides the seats too. Toggle post-processing, ice and glass
reflections, shadows, coaches, camera flashes and particles independently.
**Four officials** shows two referees and two linesmen on Native Metal
and Native Metal 4 Direct. It starts off. Both renderers share the setting.
The change applies locally on the next frame, with the crew appearing once
the game supplies the meshes. **Restore full quality** brings back the full
crowd and all seven effects while preserving the officials setting.
Close with **B**, **Esc**, **F1** or **Done**.

All effects start on. The [shared draw hooks](../shared/performance/perf_mode.cpp)
apply changes while playing and leave the simulation running. The app saves
`crowd`, `perf_hide` and the separate `four_officials` preference in
`~/Library/Application Support/RinkSide Mac/nhl_enhancements.ini` across
offline and online sessions. An explicit `RINKSIDE_PROFILE` isolates these
settings for testing. Resolution, frame cap and V-Sync stay in the launcher.

The [Metal draw wrapper](../shared/gpu/macos/rinkside_metal_officials.h)
and [Metal 4 Direct draw handler](../shared/gpu/macos/metal4_officials.h)
use the [same formations, skinning and replay history as Vulkan](renderer.md#four-on-ice-officials).
The title supplies guest memory, the local switch and a goal counter. The
Mac target omits the Windows scorer banner, so its goal hook just increments
the counter and calls the game. `NHL_OFFICIALS_TRACE=1` logs the formation
when available. Check for `[metal-officials] enabled=true` after switching on.
Add `--four-officials` to `tools/e2e/macos_direct.py` to check all four
poses during CPU vs CPU gameplay in an isolated profile.

The Mac build omits the lineup position reporter when its source list lacks
`live_score.cpp`. Builds that include the live score publisher also compile
the position reporter.

### Graphics

After installation, open **Settings → Graphics** in RinkSide Launcher.
Choices are stored in `nhl_enhancements.ini` in the install directory and
apply to the next game started from that launcher. Starting the standalone
app directly still uses its own defaults.

| Control | Mac behavior |
|---|---|
| Frame rate | Mac default preserves the original Mac timing. Offline and RinkSide online games support 30, 60, 90, 120, 144, 165 and 240 FPS caps, plus Uncapped. Direct Play retains its own timing. |
| V-Sync | Synchronizes Metal presentation with the display. Enabled by default, independent of the guest clock and frame cap. |
| Display | Windowed is resizable. Borderless fills the current desktop. Fullscreen opens a macOS Space and is the default. |
| Window size | Sets the initial size in points. On a 2× Retina display, 640 × 360 points gives a 1280 × 720 window. At 1280 × 720 points the window has 2560 × 1440 pixels. Resizing leaves the render resolution unchanged. |
| Render resolution | All Mac renderers offer 720p (default) and 1440p. Native Metal 4 Direct also offers 1080p (1920 × 1080) at 1.5× on each axis. Changing renderers preserves the 1080p choice for Metal 4 and uses the last integer scale for the other two. |
| Upscaling | System fit (default) lets macOS scale the finished frame. Bilinear and MetalFX Spatial draw into a full display resolution buffer. MetalFX adds a sharpening and scaling pass that can lower FPS. 1:1 centers the original pixels in larger windows. All modes shrink the image to fit smaller windows. |

For higher frame rates, start with **720p** and **System fit**. Metal
draws the picture and any letterboxing into a buffer sized for the render
resolution. Core Animation scales that buffer to the window. A taller screen
keeps narrow bars above and below the 16:9 picture. Previously saved choices
stay in effect, including **Off (native size)**, now labeled **1:1 (borders)**.

For a direct 1080p launch, set `RINKSIDE_METAL4_1080P=1` with the Metal 4
helper and leave both SDK scale values at 1. The renderer scales the
attachments, shader coordinates and resolves. System fit uses a 1920 × 1080
drawable for a 16:9 window that can fit it. Reapply the Mac SDK patches and
rebuild the presenter before packaging an existing checkout.

For pixel-for-pixel 1440p, select **1440p** and **1:1 (borders)** on
a display with at least 2560 × 1440 available pixels. A 1080p window with
the same settings downsamples the higher-resolution image. Source textures
and UI artwork keep their original detail.

The Mac limiter waits on the game thread at D3D Swap. With Uncapped,
menu frames that request the longer presentation interval wait seven
ticks of the fast 1000 Hz guest clock, about 143 FPS as on PC. A cap is a
ceiling. The display refresh rate and rendering cost can lower visible FPS.

### Player profiles

The launcher and standalone app share the same saves. The game stores your
favorite team, controller preset and changes from **Customize → Settings**
in the player profile. Back out of settings and wait for the save indicator
to disappear before quitting. Offline play and each online account have
separate saves. Use the same account and mode to resume a profile.

Existing saves stay in place. If an earlier Mac build created duplicate
profiles, the game can now see them. Check the loaded settings before
changing them. There is no automatic merge or sync between computers.

### Standalone game

For a local build that uses the same roster and art as the Mac launcher, set
`RINKSIDE_LOCAL_GAME` to the full path of the launcher installation’s `game`
folder before packaging. This optional path goes in the local app’s Info.plist.
The files stay in the installation and launcher updates apply on the next start.
An explicit `RINKSIDE_GAME` still takes priority. Holding Option on a local build
chooses a different folder for one run and leaves the regular app’s saved path alone.
Leave the variable unset for portable builds.

Place the app next to `game/` or `RinkSide Library/NHL Legacy/game/`, or pick
the game directory when prompted. Hold Option during launch to choose a different
installation. The launcher verifies the same executable hash as the build script.
It stores saves, logs, settings and shader caches under
`~/Library/Application Support/RinkSide Mac/`. Deleting just `user/language.txt`
brings back the language picker.

Choose **Play Offline** for regular play. The window title shows the guest
frame submissions per second over the last second. It counts completed
`VdSwap` calls. The display can show fewer distinct frames. The simulation
tick rate and the FPS counter measure different things.

### Controllers

All Mac renderers share the SDL gamepad driver. For a wired GameSir in XInput
mode, the gamepad may appear as an Xbox 360 controller even when macOS exposes
only the keyboard interface to HID. SDL uses the bundled libusb backend for
the Xbox USB interface. DualShock 4, DualSense and Switch Pro use SDL’s existing
controller support. Connect a wireless controller in macOS before playing.
A saved Bluetooth pairing alone does not mean the controller is connected.

Look for `SDL gamepad opened` in the game log to see the device name, USB IDs
and SDL player index. The subsequent `New controller connected to user` entry
shows the game assignment. The optional `gamecontrollerdb.txt` file is for extra
mappings. SDL includes standard mappings.

After building, run `tools/e2e/macos_gamepads.sh "/path/to/RinkSide.app"` with
`REXSDK_DIR` set. It loads the game’s actual input module, lists any physical
pads and checks virtual Xbox One, DualShock 4, DualSense and Switch Pro
connections, buttons, sticks, triggers and removal. It also checks a pad
connected before driver startup and a duplicate connection event. Results
go to `out/macos-gamepads/results.txt`. Test actual USB or Bluetooth transport
with the corresponding hardware.

The Mac uses the [PC controller settings](../shared/input/pad_tuning.h) in
`nhl_enhancements.ini` in the current profile. That includes stick curves,
sensitivity, remapping and vibration strength. The keyboard shares the first controller slot.
Plugging in a second gamepad still gives the second player a separate controller.

Open **Controller Settings** from Customize or the pause menu and click **Keyboard settings** to
change [match keys](../README.md#keyboard-controls). The Mac app reads SDL scancodes and uses
the same bindings as Windows. Changes save in `nhl_enhancements.ini` under the Mac settings root.
The standalone editor closes with Back or Escape. F1 opens the performance panel.

Menus keep the default keys. Use WASD or the arrows to move, Space to select, F or Escape
to go back and Tab to start. Return also works at PRESS START and Shift also sends X in menus.

## RinkSide matchmaking

Choose **Live Lobbies** to see the current public rooms, member names,
search queues and matches at [RinkSide](https://zamboni.gg/rinkside/#lobbies).
Room membership can overlap with a match. A room count is not a count of
players waiting for a game.

Choose **Play Online** and sign in with an existing RinkSide username and
password. The launcher connects to `https://play.zamboni.gg` over HTTPS.
It checks the release and downloads the latest roster when necessary.
It verifies the pack, original files and reconstructed files with SHA-256
and stages the result under `RinkSide Mac/Rosters/<digest>`. The game mounts
this roster ahead of the installed pack and skips optional mod folders.
The launcher’s Music tab can replace menu and arena tracks with WAV files. The game checks the
launcher’s mod manifest before it loads the online profile. The local music bank and titles can stay
enabled online. Other launcher file overrides require offline play (see [Player mods](game/mods.md)).
Offline saves and the original files stay in place. The Mac version follows
the upstream gameplay release used to build this port. The server may require
an update when that release changes.

For moderation the launcher sends a truncated hash of the Mac platform UUID
to the official service on sign-in and game ticket requests. The standalone app
keeps the token in memory. The Rust launcher persists its own session in
`~/Library/Application Support/RinkSide Launcher`. Both pass the game a
short-lived ticket. Online saves go
under `RinkSide Mac/Online/<account>`. Press F2 for live lobbies. **Open chat (online)** in
**Keyboard settings** defaults to Return. Return always sends while typing. Global is public to signed-in players.
Game reaches players in the same online session.

Use **Play → Online → Online Versus Play → Ranked Quick Match** in the game.
Public Windows interoperability still needs a live test with two accounts.
The public release check alone does not guarantee admission to matchmaking.

## Online Versus on a private server

This path uses the same login, game ticket, UDP tunnel, Blaze matchmaking
and in-game Versus protocol as the Windows client. Use an existing account
on a trusted development server that accepts Mac builds. Both players need
distinct accounts, the same game data and online roster, and no optional
mods. The server needs the [match server](../online/matchserver/) and
[Blaze](servers/blaze.md). The private peer-to-peer test used the Python
match server and Rust Blaze with local storage for the test accounts.

1. Choose **Private Server**. Enter the account API base URL (HTTPS), player
   name, password, game server IPv4 address and UDP tunnel port (default
   47801). Use a dedicated test password. Plain HTTP works only with
   `127.0.0.1` for both addresses. The launcher sends the password to
   `/api/login`, requests `/api/game-ticket` as macOS, then launches the
   game with the ticket. It does not save the password or login token.
2. The other player signs in to the same server. A Windows development
   client needs to target that server too. The Windows launcher expects
   the tunnel on UDP 47801. Leave Direct Play off on both clients.
3. After initial setup choose **Play → Online → Online Versus Play →
   Ranked Quick Match**. Search on both clients, pick teams, confirm
   jerseys and advance. Check that both players can control their teams
   after puck drop and that the game clocks and scores agree.
4. The Mac stores this profile under `RinkSide Mac/Private Servers/`,
   by server IP and original account name. To diagnose a stall, verify
   two distinct verified players on the tunnel and a matching roster
   in both Blaze search entries. Blaze should log a match and both mesh
   connections. An unverified tunnel can leave team selection waiting.

For development, launch the executable directly with `NHL_ONLINE=1`,
`NHL_ONLINE_SERVER` (game host), `NHL_ONLINE_TUNNEL` (host:port),
`NHL_PROFILE_NAME`, `NHL_PROFILE_ID` (original account name) and the
server-issued `NHL_ONLINE_TICKET`. Use an isolated `RINKSIDE_PROFILE`.
Leave `NHL_NETPLAY` unset. `NHL_ONLINE_TRACE=1` logs UDP counts and
roster checks. Keep accounts, tickets and logs private.

### Live scores and player positions

The Mac client builds the [shared score reader](game/frontend-and-assets.md#10-onlineclientmatchlive_scorehcpp-nhllive_score)
and the same lineup lookup as Windows. The Mac hooks in `shared/app/macos/match.cpp`
record the local side when the guest builds a new player list and check the lineup at
faceoffs until the position is known. Club Rules can put a player in a different lineup
slot from their actual position. The reporting code uses the player they control.
A new match or leaving the game clears the position. Versus, HUT and Ranked omit it.

For a signed-in player in a joined game, the Swift helper sends the board, side and
known position to `POST /api/live`. The Mac client doesn't need spectator capture or
Discord for this. Set `NHL_LIVE_SCORE_LOG=1` to see side and scoreboard updates in
the log. Play Now can exercise the score reader offline without submitting a report.

### Diagnosing an online match

The Mac client reads the current Blaze game on the network pump, using the
same registry lookup as the Windows client. It applies the shared Club Rules,
input queue, relay input handling, script clock, simulation seed, camera
and pre-faceoff readiness logic. This is separate from Direct Play. Keep both
clients on the same release and roster.

For a failed join, use the newest `nhllegacy_*.log` in the online profile's
`logs` directory. Compare by game ID and input record, since wall clocks and
render frame numbers can differ between machines.

- `[match]` and `[match-rules]` identify the session, mode and Club Rules.
- `[match-load]` records each loading stage and repeats long waits. Stage 27
  passing means loading finished. `[story-barrier]` and `[waiting]` then
  show which pre-faceoff transition is pending.
- `[match] ... reached live play` confirms gameplay on that client. The
  checker logs `[sync-check]` at the first comparison and every hundred.
  Check for differences and `[sync-vote]` warnings. A missing comparison
  on a non-checker or a disconnect before puck drop cannot establish drift.

A log with a Windows game path and MoltenVK comes from the Windows game under
Wine. The native Apple Silicon client uses Metal. Both use the same deterministic
vector log2 in this release. Look for `[det] vlogefp uses the deterministic log2f`
on both players before comparing a match.

For a return to a previous faceoff, run `python3 tools/analysis/rig_report.py`
on a folder containing the match logs. A positive `repeated_faceoffs` count
means the same nonzero checkpoint tick and all 41 trajectories appeared again
at a later input record. Only the checker logs the actual sync comparison.
Repeated controller inputs in `[versus-repeat]` are a separate network statistic.

The regular log is enough for these checks. Keep verbose network traces
private, as they can include player and connection information.

### Team Play lineups and strength

The Mac target uses the shared [lobby code](../online/client/lobby/lobby_positions.cpp)
for position picks, starting goalies and EASHL CPU players. The game ID,
team and roster slot determine each CPU player's seed. A different player
in a slot can change skating attributes at the opening faceoff. The Mac
also runs the shared [line changes](../online/client/match/team_play_lines.cpp)
after each simulation A tick for Team Play with Club Rules off.

In a Club Rules lobby with `Skaters=3`, the [strength hooks](../shared/gameplay/overtime.cpp)
select three skaters per side from the opening faceoff and apply the
[3-on-3 penalty rules](online/eashl-3v3.md). Loading the outdoor rink alone
does not establish that the on-ice lineups agree. The same code also handles
NHL regular-season overtime. Mac now builds the shared offline PWHL rules
and generates the patched guest functions against the Metal SDK. Jailbreak,
No Escape and high-sticking settings come from the in-game rules menu.
Online play still excludes these rules. No new cinematic is part of this change.

For an offline check, launch the packaged game with `NHL_3V3=1` and
`NHL_3V3_TRACE=1` and play a CPU vs CPU Play Now game. Check the first
faceoff for three skaters and one goalie per side and inspect the
`[3v3] ice` lines. Repeat without the overrides for normal five-on-five.
Keep these flags out of online sessions.

### Testing a Team Play lobby with EASHL players

Enable the dedicated game server provider and relay on the private Blaze
server. Start two clients as above with `NHL_ONLINE_TRACE=1`. From **Lobby →
Team Play Lobby**, have one player create a session with **Use EASHL Player**
set to **On**. The second player selects the host and **Join Game Session**.
Choose opposite sides, lock positions and ready both teams.

Check for `ClubRules=1` on the dedicated server, a `CONNECTED` mesh event for
each player and both `[udp] send` and `[udp] recv` for the allocated relay
port in each client log. Stay connected through puck drop. The pre-fix
Mac client could list the lobby and send to the relay but time out after
ten seconds because it waited for all socket events. The Mac target also
includes the shared tunnel reset for a dedicated game after a peer game.
To exercise that path, enter and leave a Versus session before joining
Team Play without restarting the client.

For cross-platform verification, test both three and five skaters per side
with a Windows peer on the same build version and roster. Check the
`[match-rules]` attributes, `[lineup]` and `[cpu-fill]` entries on both
machines. Compare the game ID and input index at the first divergent
`[sync-check]` on the checker. Verify continued live play through a
stoppage and the next faceoff. The offline check cannot establish network
synchronization.

### Testing a Windows opponent

Use a separate development installation with matching rosters. The
[Windows launcher](../launcher/core/src/paths.rs) accepts an isolated
configuration directory. Close any running Windows launcher. In a new
PowerShell window substitute the private HTTPS API and installation paths.
The API hostname should resolve to the same game server used on the Mac.

```powershell
$env:RINKSIDE_CONFIG_DIR = Join-Path $env:LOCALAPPDATA 'RinkSide-PrivateTest'
$config = Join-Path $env:RINKSIDE_CONFIG_DIR 'launcher.json'
if (Test-Path $config) { throw 'Choose an unused test directory to preserve existing settings.' }
New-Item -Type Directory -Force $env:RINKSIDE_CONFIG_DIR | Out-Null
@{
    server = 'https://private.example'
    install_dir = 'D:\RinkSideTest'
    auto_update = $false
} | ConvertTo-Json | Set-Content -Encoding UTF8 $config
& 'D:\RinkSideTest\RinkSide.exe'
```

The installation folder must contain `nhllegacy.exe`. Check the server
address before signing in with a dedicated test account. The launcher saves
its session in this test directory. Keep it private. The Windows setup is
based on the launcher's [settings](../launcher/core/src/config.rs) and
[online launch code](../launcher/app/src/app.rs) and has not been run here.

## Direct Play (experimental)

Use this for a two-player test on a trusted LAN or private network. The host
accepts the first peer to connect. The protocol has no authentication or
encryption. Keep the port private. Each computer needs the same branch, game
data, rosters, language and gameplay settings. Disable optional mods and use
new profiles on both computers. Keep the two first-run setup screens aligned.

1. On the Mac choose **Direct Play**. To host, leave the address blank and
   select **Host**. Give your opponent the IPv4 address shown for your shared
   network and the UDP port (default 47700). To join instead, enter the
   host's address and port, then select **Join**. Allow local network access
   if macOS prompts. A connection attempt times out after 90 seconds.
2. For a Windows peer, build the Vulkan client from this same branch using
   the [PC build instructions](../tools/build/) and start one player in
   PowerShell from the repository root. Substitute the actual paths and
   the Mac's IP. Use `-Listen` instead of `-Join 192.168.1.5` to host.
   Use `-Exe` for a custom executable and `-Port` for a custom port.

   ```powershell
   .\tools\e2e\direct_play.ps1 -GameRoot 'D:\RinkSide\game' -Join 192.168.1.5
   ```

3. The host is P1 and the guest is P2. At **PRESS START**, let P1 advance
   through **Play → Play Now**. At the team screen move the controllers to
   opposite sides. Allow the picker to settle between presses. Verify that
   the same teams appear on both screens before confirming jerseys. P1 advances to the game.
   Check that the clock, puck and play agree on both screens.
4. Quit and reopen to switch modes. The Mac stores direct games in
   `~/Library/Application Support/RinkSide Mac/Direct Play`. Windows uses
   `%LOCALAPPDATA%\RinkSide\Direct Play`. A fresh direct profile should
   face another fresh profile so that the initial questions match.

Direct Play advances its virtual clock on each swap. Mac paces the game thread
to that interval (two 60 Hz refreshes by default, or 30 swaps per second).
A faster presentation rate can otherwise advance time too quickly even when
the two peers agree. This limit only applies to the Direct Play virtual clock.
Offline and normal online play keep their selected frame rate.

Direct Play uses RinkSide's UDP input transport. The two builds negotiate
an extension to v3 for simulation input. Look for `simulation pad sync on`
in both logs. The host repeats recent game controller records and both games
apply them with a delay of 12 live simulation steps. Original v3 peers lack
this extension. Do not rely on them to stay in sync. Loading speeds, guest
timing, network jitter and different processors can still cause differences
or disconnects. The two peers also compare live simulation hashes at
puck drop and every 120 live steps. A mismatch ends the Mac session with
a warning. One local run loaded different away players after rapid menu
input. Restart both clients if this happens. Windows interoperability
remains unverified.

## Data and feature coverage

The game opens files through read-only host mounts. Enabled local mod folders
take priority offline in reverse load order, then the installed `_mods` pack, then
`_compiled`. Directory contents merge by filename. The guest cache has its
own writable directory. The league switch uses `_mods/db/teams32.txt` and
`_mods/db/nhlng.db`. Use a matched roster and art pack. A stock installation
leaves the game in its 30-team mode.

Two native Mac processes reached live gameplay through private Ranked
Quick Match on loopback. Both used the same roster reconstructed from
the public service. The test exercised login, roster checks, the verified
UDP tunnel, matchmaking and team selection. Two Mac clients exchanged
invitations and game messages using virtual controllers, including
declining, resending, accepting and joining the same session. A read-only
check verified Global history, lobby retrieval and unsent keyboard input
against the community service.
Two Mac clients also joined a private Team Play session with EASHL
players through the dedicated relay and played past puck drop.
These tests did not exercise remote
latency, a Windows peer, a complete match or persistent results. Servers
that enforce a supported release or machine ID may decline this experimental
build. Public matchmaking, cross-platform invites, voice, spectating, HUT
and full club play are unverified or incomplete.

[GM Connected](online/gm-connected.md) uses the same six schedule periods
as Windows. In a local test through a strict HTTP/1.1 gateway, the Mac
client opened My Leagues, loaded a 32-team league set to **To Season End**
and advanced it to June 23. Public play remains unverified. For connection errors, use **Report a problem**
in the launcher. It checks the offline profile and the signed-in player's
online profile for the [latest game log](launcher-and-release.md#apple-silicon).

<details>
<summary>GM Connected screenshots from the local Mac test</summary>

| Test | Before | After |
|---|---|---|
| Open My Leagues through a gateway that requires CRLF and a nonempty Host | ![Connection error after three HTTP 400 replies](images/gmc-mac-before.png) | ![My Leagues showing both test leagues](images/gmc-mac-leagues.png) |
| Open and advance a league set to To Season End | ![Competition download stalled with the header fix alone](images/gmc-mac-stalled.png) | ![League hub on June 23 after the schedule advance](images/gmc-mac-advanced.png) |

</details>

The native F1 panel includes performance controls, goal cards and voice chat.
Voice defaults to off. Select Hold V or Open mic to enable it. F7 toggles
microphone mute. A live voice session can prompt for microphone permission.
The game uses the shared Opus mixer with SDL audio devices. Native cards
and the join chooser use AppKit, with different artwork and controls from
the Vulkan overlay. The shared save migrations are built in. Test on copies
of old saves first. Mac mod writes are limited to mapped title data pages.
Local builds do not update executables. See [distribution builds](macos-release.md).
Online options may still appear in the original menus. Leave existing saves
in their original profile. Test franchise play with a new save.

## Verification

To check the public service without signing in, run the following from the
checkout. This reads the release, reconstructs and rechecks the roster in a
temporary folder and prints live room counts. It does not post chat or join
a queue.

```sh
swiftc -target arm64-apple-macos15.0 launcher/macos/Online.swift \
  launcher/macos/Community.swift tools/e2e/macos_online.swift -o out/check-online
out/check-online "$PWD/out/game"
```


Run `python3 tools/e2e/macos_smoke.py` from the checkout. It checks code signing
and ARM64 slices, launches the packaged client, presses A through an SDL virtual
controller, checks the saved language and distinct 720p Metal frames, then exits.
It also checks the generated splash, title and intro files for stock artwork.
The smoke and performance scripts set `NHL_TEST_SPECTATE_UI=1` for offline
runs. Before the game starts, the client simulates one watcher and then zero.
It opens `cache:\fe\ion\game\rinkside\rsstate.big` for each and compares the
bytes with the expected menu movie. Look for `[macOS] Spectator state verified`
on each launch, including after `generated files reused` on the second
performance run. This check requires no match, account or relay.

For a live late join, look for `RSGO true`, then `[spectate-ui] menus told: on true go true`
and `[observer] feeder reset at StartMatch`. The lobby event is intentionally
suppressed while the online menu starts the match. Test crossing an
intermission and choosing a free position as separate steps.
The script prints the directory under `out/` containing the log, PPM frames and
isolated profile. To check another installation or app, pass `--game` or `--app`.
The executable also accepts `RINKSIDE_GAME` and `RINKSIDE_PROFILE` in its environment.

For visual checks, run `out/macos/RinkSide.app/Contents/MacOS/RinkSide`
with an absolute `RINKSIDE_GAME` and a disposable `RINKSIDE_PROFILE` under
`out/`. The launcher sets the refresh clock, Metal resolve and presentation
defaults, resource paths and working directory before starting the engine.
Launching `nhllegacy` directly with uncapped timing can produce single-frame
changes in jersey brightness on the benches during the opening camera shot.
Check the same shot and live play in both Play Now and NHL Threes using the
launcher before attributing a difference to the rink. With default display
settings look for `MetalPresenter: display sync on, upscaling system`.
`REX_SCREENSHOT` writes `guest_output_<frame>.ppm` into the working directory.
Keep raw frames in the disposable profile and remove them after inspection.

Run `python3 tools/e2e/macos_graphics.py` with the same optional paths for
five isolated offline boots. It checks system fit in a window and fullscreen,
the render target, Metal presentation options and submitted frame caps,
including 1440p with enlargement disabled.
The logs in `out/evidence/` record the draw scale and final output size.
Check desktop and Space transitions visually and play through puck drop to
measure gameplay separately from startup.

Run `python3 tools/e2e/macos_performance.py out/macos/RinkSide.app out/game`
with your app and game paths. This opens the panel via SDL F1, changes every
row, restarts with the same disposable profile, opens via View + RB and
restores full quality. A third boot switches back to one referee and checks
that the quality reset preserves this choice too. Logs and settings snapshots
go to `out/evidence/performance/`.

Run `python3 tools/e2e/macos_profile.py` with the same optional paths to
test two offline launches using a disposable named player. It changes the
display name while keeping the account ID, checks for a single profile and
its header, and writes logs and frames under `out/evidence/`. Inspect
`reload-1800.ppm` for the Calgary matchup and `reload-2700.ppm` for Hybrid
controls. To check later edits, switch vibration off, change shooting to
Always Up, back out, quit after saving and reopen Controller Settings.

Run `python3 tools/e2e/macos_netplay.py` for a two-process loopback check.
It launches two fresh clients with independent controllers and profiles,
checks that both acknowledge the peer, then compares the frame numbers and
buttons for inputs from each side. Use `--live-ticks 600` to drive the English
32-team Play Now menus and compare the puck, skaters, goalies, clock, seed
and statistics from the first puck drop. Menu navigation is timed. For
diagnosis compare the two `probe_digest_*.csv` files starting at the first
row with `live=1`. The optional digest contains per-tick hashes only.
A loopback pass alone cannot validate a full game against Windows.

Visually check the RinkSide logo on the initial clouds and at PRESS START.
For a gameplay check, open Play → Play Now. With the 32-team pack select Vegas
away at Minnesota. Advance through jerseys, inspect the lineups and press Start.
Confirm the faceoff, clock progression, team textures and audio. Press Return
to test pause, then close the client and reopen the same profile.

## Implementation

The top-level CMake project selects [the Mac configuration](../tools/build/macos/configure.cmake)
on Apple hosts. The [Mac source inventory](../tools/build/macos/engine.cmake)
lists `hut_site.cpp` and `hut_pictures.cpp` as platform exceptions because
only the Vulkan HUT overlay uses them. Both platforms build `hut_squad_reload.cpp`.

The Mac manifest shares the function map and adds Metal SDK
switch-table and job/replay corrections. A registration table keeps the same
call order without compiling a single function with thousands of call sites.
The local compatibility headers adapt ReXGlue's newer hook and logging API.
The Metal patch handles module staging, render target resolves, readback and
audio buffering. It also gives the thread-stop exception a single type
identity in rexbase so the kernel can catch shutdown requests thrown by
the XAM input module. Rebuild the SDK libraries together when applying
this change. A second SDK patch merges read-only host directories without
copying the game tree. The third patch supplies the optional Direct Play clock.
The Metal XMA patch ports the Windows output-ring fix to the pinned SDK.
An empty decoder pass leaves the output valid so the game cannot confuse
a drained ring with a full one and replay old samples. Both decode and
consume-only passes clear the flag when a write fills the ring.
The profile patch exposes a typed XAM setter. After title load and before
guest startup, `BindContentUser` assigns the same XUID used by the game's
sign-in hooks to the storage profile. This lets enumeration and load find
packages written under that account. Unnamed offline play keeps the SDK
default. The display patch configures CAMetalLayer display sync and
the final presentation rectangle independently of guest rendering.
The shader patch reuses Metal libraries when the shader stage and translated
DXBC match, even if the guest shader variants differ. Startup replay can
still read the previous cache keys. For deferred draws the command processor
prepares texture and sampler bindings, then the existing Metal workers finish
conversion and pipeline creation. The encoder waits for the actual pipeline.
Geometry emulation and memory exports keep their synchronous paths.
Run `prepare-sdk.sh` before rebuilding an existing SDK checkout.

### Gameplay frame pacing

**Metal 4 Direct** requests two CAMetalLayer drawables with V-Sync off
to limit display latency. With V-Sync on, it requests three. The extra
drawable lets Metal keep presenting while the compositor retains an earlier
frame. This can add a refresh interval of delay. The choice follows V-Sync
at every FPS cap, Mac default and uncapped. For a steady cadence, try a
cap matching the display refresh rate. At 90 FPS on a 60 Hz display, one
refresh can advance one game frame and the next can advance two.
Direct Play keeps its own simulation clock. Controller polling, the GPU
resource ring and its completion fences are unchanged. Native Metal keeps
its existing presentation behavior.

Metal 4 can start the arena work before the guest asks to present it.
After the last tile of the guest's 1280 × 720 multisample color image,
the renderer can submit one early batch on the existing queue. The guest
dimensions are the same at all three render resolutions. The next frame qualifies if
the previous scene was ready more than 1 ms before swap and the earlier
GPU work had finished by then. The renderer checks the completion event
without waiting. This works independently of FPS, display sync and the
guest clock. Both batches share a frame allocator and retain resources
through the final completion event.

Enable `RINKSIDE_DIRECT_TIMES=1` to see `Metal4 early scene` markers.
The Mac test rig reports the number of early batches and median lead
time during the match. Lead time measures how early work was sent to
Metal. Use the separate presentation intervals to evaluate smoothness
and check for long gaps under load.

Run `tools/build/macos/prepare-sdk.sh` before rebuilding to upgrade
an existing presenter. Confirm `MetalPresenter: Metal 4 drawable count 2`
with V-Sync off and `MetalPresenter: Metal 4 drawable count 3` with it on.

To compare both queue depths, use a built launcher and an isolated test user
with the first-run prompts completed. Run each command on the same display,
with the same profile inventory if using `--metal4-profile`. Leave the window
visible throughout each sample. To compare other settings, replace
`--fps 60` in both commands with `--uncapped`, `--fps 0` for Mac default, or
any launcher cap. Add `--vsync` to both commands for display sync.

```bash
python3 tools/e2e/macos_direct.py --app "$APP" --game out/game --user "$USER_DIR" --mode metal4 --resolution 1440 --fps 60 --legacy-pacing
python3 tools/e2e/macos_direct.py --app "$APP" --game out/game --user "$USER_DIR" --mode metal4 --resolution 1440 --fps 60
```

The rig enables `RINKSIDE_FRAME_TIMES=1` and saves a report next to the log.
`MacFrame` measures game submissions. `MacPresent` uses microseconds of system
uptime to measure the interval from the present command to the drawable’s
reported presentation time. This interval excludes the physical controller,
game input sampling, simulation and panel response. The summary skips the
first second after live play begins, counts missing presentation timestamps
separately and reports both presentations per second and long gaps between
displayed frames. The comparison flag `--legacy-pacing` sets
`RINKSIDE_METAL4_LEGACY_PACING=1` for that process only. It selects the
opposite drawable count, leaving the cap and V-Sync setting alone.

For a sustained run, use `--uncapped --seconds 360` in place of `--fps 60`.
Starting at two minutes of match time, the report also groups live frames
by elapsed minute since puck drop. Stoppages advance the clock and leave
fewer seconds of live play in that minute. Each row gives the live sample
length, FPS, p99 frame time and count of frames over 50 ms. Metal 4 also
logs the macOS thermal states observed across the whole interval, including
stoppages. These are system readings. Changes in scene complexity or other
work on the Mac can affect FPS even within one thermal state.

With an explicit FPS cap, the render thread requests macOS
user-interactive scheduling priority at its first D3D swap. This helps it
resume frame preparation on time. For waits longer than 2 ms the limiter
sleeps for seven eighths of the wait, then sleeps until the original frame
deadline. This reduces timer jitter without busy-waiting. Mac default and
Uncapped skip both changes. The launcher passes the same FPS setting to
signed-in and offline games. Direct Play uses a separate lockstep clock
that advances on each swap, so it bypasses the cap and fast guest clock.

The Mac render thread calls the original D3D completion check. If the GPU
is still busy after 50 microseconds of polling, the thread sleeps for
100 microseconds between checks. This follows the PC wait policy and saves
CPU time in long waits. A successful check returns immediately.
When a fence is still pending, the render thread checks for an SDK
stop request. This lets it exit during shutdown even if the GPU has
already stopped advancing the fence. The guest job poll also checks for a
stop request in case the worker producing a render job has already exited.
The simulation clock, controller input and frame cap remain unchanged.

To compare against continuous polling, run the same offline Play Now
matchup with `NHL_GPU_POLL_SLEEP=0` and again with the variable unset.
Warm the shader cache first. Keep the window size, render resolution, frame
cap, V-Sync and camera the same on both runs. For a timing trace, set
`XE_FRAME_PACING_CENSUS=1`, `XE_FRAME_PACING_SLOW_WALL_MS=19` and
`XE_FRAME_PACING_SLOW_AFTER` to a swap number near puck drop. Use
`FramePacing` to compare equal groups of 128 submissions during live play.
`FramePacingSlow` includes individual gaps and GPU waits for up to 400
events. Stop counting individual gaps if the log hits that limit. These
timings measure submissions, not when the display shows each frame.

For short CPU traces, set `RINKSIDE_FRAME_TIMES=1`. Each `MacFrame` line
reports microseconds between consecutive D3D swap returns. `prep` includes
game work, thread scheduling and synchronization before entering the limiter.
`limit` covers the limiter, `swap` covers the original D3D call and `total`
covers all three. Per-frame logging adds overhead, so enable it on both
sides of a comparison. `live=1` means the last simulation tick reported
active play. Compare equal stretches of consecutive live frames, excluding
the first 100 after puck drop and the last 30 before a stoppage. Check
the 99th percentile and gaps over 20 ms alongside the mean FPS.

### Animation blend counts on Mac and Windows

The December 22 Mac fault at `0x2FFA4004` came from the byte load at
`0x832279B0` inside `sub_832278D0`. The loop still had `0x99C5C7F0` transforms
left. The source flag cursor was `0x2FFA4000` and the transform cursor was
`0x2FFA3FF00`. With a missing source mask and a zero transform offset these
start at 16 and 0. Advancing them by six and 96 bytes per pair gives the
same 134,154,920 pairs and an inferred starting count of `0xA9C3DD40`.
That resembles a guest pointer. The crash report does not contain the
original descriptor or a record of its writes.

Both targets translate the same game functions. `sub_82C50D58` obtains a
count through the animation layout (follow +4, then +40, read +4).
`sub_82C4F710` can also supply a count from a serialized record.
`sub_82C4F5D0` saves r10 at +12 of a 16-byte-aligned descriptor. The
command visitor dispatches via `sub_8321D0A8`. Its callback
`sub_82C7E2E0` adds the offset in the second operand to the current
command page, loads descriptor +12, saves it at sp+88 and reloads it
into r7 before the blend. The source pose comes from a separate slot
indexed by the first operand. A bad operand pair could explain both
symptoms. The saved crash alone cannot identify which value changed
first, or establish a Windows occurrence.

`shared/gameplay/animation_blend.cpp` checks that three times the transform
count fits the layout and both pose masks using 64-bit arithmetic. It
skips the blend before the pose writes and the remaining-channel pass
in `sub_8321F358`. The enclosing command still releases its references.
The check runs with either one or four officials. The first four anomalies
log automatically. With `NHL_ANIM_BLEND_TRACE=1`, four ordinary blends also
log. When `matched=true`, compare `loaded` at the destination lookup with
`count` at blend entry on the same thread and guest stack. Differences
narrow corruption to the interval between the two hooks. The diagnostic
sample never determines whether to execute a blend.

A separate Mac Play Now capture faulted in the child word loop in
`sub_8321AC88` at guest address `70000000`. Its caller `sub_83243650`
now checks for a complete scope on the stack at +60 and verifies that the
child range fits the word vector at +76 before dispatch. An invalid pop
logs the stack and child range and returns without decrementing the stack.
This does not establish which command originally damaged the reader.

### Replay callback on Apple Silicon

At the end of `sub_8361D068`, the renderer tests the current match flag
and calls slot +28 of the replay service it captured earlier in the frame.
The flag alone does not guarantee that the callback is still available.
A crash with `InvalidFunctionTrap` and guest address zero at this call
corresponds to the PowerPC instruction at `0x8361D510`.

The Mac build runs `tools/codegen/macos_replay_gen.py` on the recompiled
game sources. The generator checks the original instruction sequence before
emitting the override. If the saved service is missing or has changed,
its table is null, or the loaded target is zero, the renderer takes the
existing exit at `0x8361D514`. The first four skips log the cause. Normal
updates still use the original target and frame delta. The match flag,
simulation, replay recording and global invalid-call handler are unchanged.

### Command readers on Apple Silicon

A separate offline crash occurred in `sub_83235158` at the 32-bit command
read at `0x832351E8`. The cursor was `0x6FFFFFFF`, one byte before a protected
page. A later test reached the same instruction at the start of a
protected page (`0x7FC80000`). A second visitor, `sub_8323E188`, faulted
on the same kind of read at `0x8323E1E0` when its cursor reached the first
protected byte at `0x2FFA4000`.

Both visitors use `mach_vm_read_overwrite`
for the first word when entering a 4 KiB guest page and for any word
straddling a page boundary. All four bytes must be readable before decoding
in guest byte order. Other words on that page still use the original load.
Each visitor tracks only its own most recently checked page.

If the read fails, the visitor returns through its own epilogue so the
caller still runs cleanup. In the second visitor this exits at `0x8323E214`
before dispatch to `sub_8323ABD8`. Each visitor logs its first four failures
with the instruction address and cursor. Look for
`Stopped unreadable command stream`. The cause of the invalid cursors is still unknown.

### Simulation stalls during scene cleanup

A local match can stop advancing while Metal continues to present frames.
In the December 25 session the simulation thread reported nearly 75 million
expired waits in 25 seconds. The last protection retry was at guest address
`0x1D`. Passing a scene reference of 5 through `sub_8322CDD0` reproduced
both symptoms. The original log does not identify the writer of that slot.

The release at `0x8322CDF8` calls `sub_82623E18`, which atomically decrements
a word at reference + 24. Retrying page protection cannot align this word.
`NhlSkipSceneParameterVtableRelease` skips the release for the known scene
vtable, references in the reserved low 64 KiB and unaligned or wrapping
counters. The rest of the destructor still runs. The first four skips log
the reference. After a scheduler timeout the Mac watchdog sleeps 1 ms
between polls and logs at most once per waiting thread every five seconds.
It still waits for completion.

The Metal SDK also leaves the [allocator's free-list pop](game/simulation-and-netplay.md#73-sharedruntimefreelist_lockcpp-nhl_freelist_lock)
without the exclusion the Windows build uses. Concurrent pop and reuse
can give two jobs the same storage. Mac serializes push, pop and detach
on the same head. The lock is released before a refill or a job runs.
Normal worker scheduling stays enabled.

After a Mac build, run `python3 tools/tests/test_macos_freelist.py`.
Six threads share twelve nodes and perform 900,000 pop and push pairs
per run. Each of ten runs must return every node exactly once. The
script prints the folder under `out/` containing `result.log`.

For a local check, run Play Now past three minutes after puck drop with
`NHL_DET_PASS_TIMER=1`. Check that A ticks keep advancing through stoppages
and that the log contains no `[jobs]` timeouts. Swap counts alone cannot
confirm simulation progress.

### Quitting while a movie is playing

The SDK can stop the job workers before the movie player reaches its
closing state. A decoder waiting on picture buffers in `sub_8278AFD8`
would then sleep indefinitely. On Mac the decoder, its teardown and
the expired job watchdog use `KernelThread::SleepFor` so the SDK can
stop those threads during the wait. This leaves normal playback and
the timeout for closing a movie during gameplay unchanged.

### Metal frame preparation and presentation

The native Metal module runs in both offline and signed-in sessions.
The GPU command worker requests user-interactive priority at its first swap
so it can keep the encoder supplied with work, including at Uncapped.
This is separate from the render thread priority described above.
Updates entirely within the 32 texture fetch slots track changed slots once
per packet. Mixed register packets still use the per-register path.

Sequential type 0 packets with two or more draw or fetch register writes
use the same reader as SET_CONSTANT, splitting at the command ring boundary.
Metal checks draw register ranges against a table of consecutive valid
addresses generated from `register_table.inc` at compile time. This lets
the worker write ordinary draw state in order without looking up each
register's metadata. Gaps retain the usual checks, repeated FIFO writes
stay individual, and fetch writes still track changed texture slots.
Scratch, coherency and color lookup table writes keep their side effects.

During replays the game frequently overwrites data still in use by the GPU.
Metal stages uploads up to 1 MiB in the existing 128 MiB ring, including
400, 528 and 816 KiB transfers that previously needed separate buffers.
The limit for unsubmitted data stays at one eighth of the ring. If a slice
is unavailable, a dedicated buffer keeps the transfer ordered without
waiting for free space.

When a completion check retires multiple Metal submissions, the command
processor compacts the shared memory range index once for the group. It
still processes each submission’s resource releases in order. For a
multi-page upload, each overlapping range is tested on the first page it
shares with the upload. This avoids copying and sorting duplicate entries
while preserving the distinction between open and submitted work. Neither
path bypasses the fence that protects an in-flight upload.

For texture dependencies the command processor skips empty producer
queues and visits only occupied bits in the existing 64 KiB page index.
The precise overlap and producer type still decide whether a draw must
wait. There is no change to texture data, shading or draw count.

A single vertex or index range goes straight to the shared memory page
scan after validation. Batches still sort and merge their ranges. Both
paths use the same allocation, lock, invalidation flags and upload logic.

When all requested texture slots are current and no memory watch has
reported an invalidation, the cache can reuse its bindings. A watch
notification still forces a reset. Metal checks base and mip flags in
one atomic read at preparation and checks them again when binding.
For a new render pass, the encoder looks up each active attachment
descriptor once. It reads texture sizes for traffic statistics only
when the pass census is enabled. Load, clear, store and resolve actions
remain unchanged.

To measure replay cost without an idle human skater, start Play Now with
the controller in the middle on Select Teams. Confirm Yes when asked
to continue without choosing a side. Use the same teams, difficulty,
display settings and period length in each run. Start measuring at the
first live frame and record goal replays separately from live play.
For diagnostic runs, `XE_METAL_DRAW_PHASE_TIMING=1` logs the time
through vertex fetch, texture routing and encoder setup in
`MetalDrawPhases`. Compare these with the draw counts in
`MetalFrameStats` for the same 128 swaps. Turn detailed timing off
for a final gameplay check. CPU games do not follow a fixed script.

The Mac app publishes batches of 4096 bytes to the encoder and lets it
poll up to 512 times before sleeping. Drains with outstanding published work wake the
encoder immediately. To compare with the previous scheduling, set
`XE_METAL_ENCODE_PUBLISH_BYTES=2048` and `XE_METAL_ENCODE_SPINS=4096`.
At a drain, the command processor can encode up to 4096 bytes of its
own unpublished commands if the Metal worker has finished all published
work. This avoids waking the worker just to wait for it. The shared
positions stay unchanged. The next publication transfers encoder state
back to the worker. With work outstanding the original wait still applies.
Set `RINKSIDE_METAL_INLINE_TAIL=0` to disable this optimization for comparison.
The `waited` and `ms/frame` fields in `MetalEncodeStream` measure blocking
on the worker. They exclude encoding on the command processor, so also
compare total frame times and GPU busy time.

For sustained tests, keep the game running through multiple stoppages
and compare the 128-swap `MetalFrameStats` windows with
`XE_METAL_GPU_BUSY=1`. After the first puck drop, `live=0` also includes
cutscenes and faceoffs. It does not identify a goal on its own.

For matching RGBA8 textures with the game's BGR swap and 256-entry gamma
table, Metal applies both operations in one pass into the mailbox. This
eliminates an intermediate render and copy. Other formats, different sizes,
piecewise gamma and unavailable pipelines keep the existing path. To compare,
set `RINKSIDE_LEGACY_PRESENT=1` before launching the game. Look for
`Metal: combined RGBA8 swap and gamma correction` in a normal launch.
These changes leave the simulation clock, netplay and Direct Play pacing
unchanged. Re-run `prepare-sdk.sh` and rebuild the Metal module when updating
an existing SDK.

### Metal shader warmup

Before the first frame, the Mac replays the profile’s stored pipelines and
adds missing states from [the warmup list](../shared/gpu/macos/metal_warmup.inc).
The 424 recorded pipeline states cover menus, arena presentation, the
opening face-off, gameplay and CPU vs. CPU goal replays. First launch
can take a few extra seconds. Later launches reuse
the Metal libraries and archive. Unseen materials and effects can still
compile during play.

The app passes the selected installation’s `_compiled/shaders` folder to
the Metal module. The list describes ranges in local FXO files, vertex
layouts, unused outputs in depth passes and Metal pipeline settings. It
contains no shader programs. The module checks reconstructed programs and
pipeline descriptions against their SDK content IDs. A missing or modified
file skips the affected entries. The warmup augments the in-memory replay
without replacing the profile’s shader files. It requires title 454109EC and
the pinned SDK’s Metal pipeline format 20261027.

To refresh coverage, play the desired modes in disposable profiles with
`RINKSIDE_METAL_WARMUP=0` and exit cleanly. Include the existing coverage
when recording because the generator replaces the list. From the repo root
run the following with the extracted game directory and one or more profile
roots containing `cache/shaders/shareable`.

```sh
python3 tools/build/macos/shader_warmup.py "$GAME" "$FIRST_PROFILE" "$SECOND_PROFILE"
```

Only commit the generated metadata. Keep the game files, raw shader caches
and device libraries local. Rebuild the Metal module and launch a fresh
profile. Check `RinkSide Metal warmup` and `shader storage rebuilt` before
`IssueSwap #0`. A subsequent launch should report library hits. To compare
with ordinary startup replay, set `RINKSIDE_METAL_WARMUP=0` on a separate
clean profile.

To check a camera cut, compare the same Play Now matchup and presentation
settings in a fresh offline profile and again in that profile after a clean
exit. Let the intro play through the opening face-off. Check the timestamps of
`IssueSwap` groups across the switch to the player camera. At a 60 FPS cap,
60 submissions take about one second. Compare `msc_dup`, `stall_build_ms`,
`deferred_wait_ms` and `async_skips` in `MetalShaderCensus`. The build counters
alone do not measure the time between displayed frames.

### Audio buffering

The Mac app requests 256 sample frames per SDL buffer, one guest mix period
at 48 kHz. Pulling four periods together could leave isolated silent blocks
in the intro music even with a full guest queue. This default applies to
windowed, borderless and fullscreen play. For comparison, set
`SDL_AUDIO_DEVICE_SAMPLE_FRAMES=1024` in the test process.

The first bus effect on the guest mixer thread requests user-interactive
priority to keep up with the Metal workers during a replay. The mixer still
runs the game's original code. The Mac game wrapper lets the mixer queue
32 periods of 256 samples at 48 kHz, about 171 ms when full. This gives
playback about 43 ms more protection against a stalled producer and adds
the same amount of potential audio delay. To compare with the prior
128 ms queue, launch with `RINKSIDE_AUDIO_QUEUE_FRAMES=24`. The SDL
device buffer still requests one period per pull.

The [Mac audio patch](../tools/sdk/rexglue-metal-audio.patch) gives a
draining 32-period stream a bounded fallback during pauses and window
changes. After the queue has reached 28 periods, falling to 20 or fewer
allows up to seven extra periods (about 37 ms) before the usual fade to
silence. Each extension uses two overlapping windows with the same timing
across channels. Only original periods return credits to the producer.
Steady playback uses the existing queue depth. During recovery the sound
can stretch briefly. A longer interruption may still be audible.

After preparing the SDK and building the Mac game, run
`tools/e2e/macos_audio.sh`. It compiles the SDK mixer with an offline output
device, simulates a producer missing 36 or 37 pulls, and verifies steady
playback, credit counts, long stalls, split device pulls and stream reuse.
Results go to `out/macos-audio/results.txt`. The test does not exercise
CoreAudio hardware, game thread scheduling or the macOS window manager.

Every two seconds the app checks the cumulative underrun counter. A change adds
an `NHL audio:` entry to the normal session log with the most recent swap
number. This marks the reporting interval, not the exact frame of the gap.

For continuous audio checks, set `NHL_AUDIO_STATS=1` in a local test process. Inspect
`NHL audio:` during menus and gameplay, then `SDL playback pulls` after
a clean exit. Those counters measure queue underruns and device timing.
CoreAudio can request two short buffers together. An interval above the
threshold alone does not prove audio was lost. Listen to the intro and the
arena audio, and check for isolated silent 256-frame blocks in a test capture
if needed. A full queue cannot detect silence already present in the mix.

The read-only rendering mount can supply same-size
replacements to both file reads and mapped views for the arena art.
