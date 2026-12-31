# RinkSide for Windows on ARM (ARM64)

This is the native Windows ARM64 (`win-arm64`) build of RinkSide 0.41.0: the
same game executable and Rust launcher compiled for `aarch64-pc-windows-msvc`
and rendering through Vulkan, with no x64 emulation in the game path. It was
built and tested on a Snapdragon X Elite laptop with Adreno X1-85 graphics
(Vulkan 1.4.351) running Windows 11 ARM64. Other ARM64 machines and drivers
are untested.

The port is published as ARM64 release zips on the fork
(`carter-a-lim/Rinkside-ARM64`, tag `v0.41.0-arm64`) and on the server's ARM64
update channel (`/updates/arm64`, published with `tools/deploy/publish_update.ps1
-Platform arm64`). The ARM64 launcher updates from that channel; the x64
channel (`/updates`) is separate and never pulled by an ARM64 build (see
[Updater](#updater-and-online-play)).

You must own NHL Legacy and provide your own legally dumped copy of the game.
See [README.md](../README.md) for legal requirements.

## Status

### 0.41.0 (merge-041)

Upstream v0.41.0 is merged into the ARM64 port as commit `98aac1af7` (parents
`8f141e9e4` merge-039 and `f5ad9e6c8` tag `v0.41.0`); the release notes commit
for this release is the `v0.41.0-arm64` tag. It brings offline NHL Threes
(Play > Quick Modes > NHL Threes: 3v3 on the smaller rink with MoneyPucks,
3 starters + 2 substitutes + a goalie, goal limit or three periods), the
December 30 rosters (137 teams, ECHL/NCAA), the HUT lineup editor, referee
announcements, and upstream's shader preparation for the Direct renderer.
The merge kept every ARM64/Adreno fix: upstream's known-pipelines preparation
(`known.bin` + `pipelines.bin` in `direct_shaders`, 315 pipelines from
`game/_compiled/shaders`, about 13 s on the first launch and about 3 s after
that, `left_out=0` throughout) replaces the local `pipelines.txt` manifest;
the image memory slabs, the first-upload hash skip, the Adreno X1-85
celebration-shader skip (`2dfe5a22d6a2f23b` / `ps c8089d7eb345894a`), the
opt-in range check and draw diagnostics, the pacing-thread priority and the
job-watchdog throttle are unchanged. Verified on this laptop: Threes CPU vs
CPU live play median 72.4 fps (p10 61.2, min 55.6, 0 s below 25, frames max
30.6 ms), Play Now CPU vs CPU median 71.4 fps (p10 57.5, min 48.4, 0 s below
25, frames max 121.7 ms, 4 frames >= 50 ms in 10,929), no device lost, WER
LiveKernelEvent 141 count unchanged (185).

### What works

- Boot splash, PRESS START and the menus at ~100-120 fps when the window is
  in the foreground (`[nhl-vk-fps] fps=119.8 frame_ms=8.35 draws/frame=171`).
- Play Now -> Select Teams -> Select Jerseys -> Advance to Gameplay -> match
  load -> intro cutscene -> live gameplay, with scoreboard, goals and replays.
  Verified both from the launcher's **Play offline** and through the
  launcher's **Install** tab.
- Gameplay in the deterministic bench match (`tools/e2e/bench_playnow.ps1`
  profile, seed 1, warm shader cache, focused) with single-pass scene
  rendering and present-ahead 2 (both default): median ~66-73 fps, p10
  37-53, 0-1 seconds below 25 in the measured windows. The within-match A/B
  in ARMN-218 measured ahead=2 at median 73.1 / p10 52.8 / 0 of 54 s below 25
  against ahead=1 at 65.9 / 39.9 / 1 of 55 s. Earlier runs before those
  defaults (ARMN-212, ARMN-214) measured ~40-46 fps focused.
- The match-load crash is guarded: the clean build (`dac2b776`) had 0
  access-violation crashes in 20 launches (19 loaded, 1 froze after an OOM;
  see [Known open](#known-open)).
- The launcher's **Install** tab works end to end with an ARM64 payload:
  choose the `.iso`, install, **Play offline**, reach a live match.
- The Bellingham HC custom-team mod (a data-only loose-file mod in
  `<install>/game/mods/bellingham-hc`) loads and plays. Rename the folder to
  `_bellingham-hc` to turn it off. Online play is off while any mod is on
  (the game's own rule).

### Known open

- **GPU-bound stall clusters.** In some sessions gameplay collapses to
  8-16 fps for 1-3 s every ~10-20 s. The render thread is parked in the
  guest's GPU wait poll (`sub_827EDAB0+0x3DC` -> `sub_827E2BC8`, our
  `frame_pacing.cpp` 100 us timer sleep), the GPU Commands thread is ~40%
  busy and ~53% waiting on the driver/GPU, the GPU Submission worker is
  idle, `WaitForPresenter` is 0 ms and the presenter paint is 0.3-0.8 ms.
  The GPU work per frame is unchanged (~1400-1800 guest draws, ~25-30%
  skipped by single-pass), so the slowdown is in the Adreno driver/GPU.
  External GPU contention was ruled out (no other process above ~7% during
  slow seconds; the game's own 3D utilization drops to 9.75-37% at the
  dips). This system exposes no GPU clock counter. Not fixed.
- **The guest OOM is a heap-sizing problem, not a leak.** During match load
  the AssetStream worker allocates ~155.6 MB of rendering assets into the
  202 MB GlobalPP heap, which runs out while the 222 MB pool at `EF4DF000`
  still has ~86 MB free (the game sizes GlobalPP to all remaining physical
  memory minus 3 MB). The OOM guards (sites 9-13) make the game survive the
  failed allocations, but 1 in 20 launches still froze after an OOM (the
  render thread blocked in `RtlEnterCriticalSection(0x83D30430)` inside
  `sub_83696078`; the lock holder was not identified). The OOM itself is
  not fixed.
- **Models in wrong spots / twitchy.** Reported during play; not diagnosed.
  `NHL_SINGLE_PASS=0` (or the live `sp=0` diag token) restores the original
  two-pass scene path for an A/B.
- **FidelityFX is disabled on ARM64.** The pinned FidelityFX SDK's ffx-api
  CMake supports only `VK_X64` and `DX12_ARM64`, not `VK_ARM64`, so there is
  no ARM64 `amd_fidelityfx_vk.dll`. The SDK is configured with
  `-DREXGLUE_ENABLE_FIDELITYFX=OFF` and the game runs the default bilinear
  path (no FSR/CAS). The `amd_fidelityfx_vk.dll` in the install and payload
  is the x64 DLL and is unused by the ARM64 build.
- **Online play is off while mods are on** (the game's own rule; the
  Bellingham HC mod is on in the install). See also the updater caveat
  below.
- **First match with a new team or jersey compiles new Adreno pipelines on
  demand** (150-440 ms hitches each). The pipeline cache
  (`<user_data_root>/cache/shaders/shareable/454109EC.{xsh,fbo.vk.xpso}`)
  persists and the next run precompiles it at startup. A cold cache match
  can freeze for ~11.7 s at match load (467 pipeline creations).
- **The launcher's `build.ps1` test step exits 1** on the empty
  `rinkside-setup` test harness (Windows installer detection, os error 740).
  `cargo test --release --workspace -q --exclude rinkside-setup` passes the
  34 real tests.
- **`tools/release/package_online.ps1 -Arm64`** stages the ARM64 release
  (`out\build\win-arm64-vk-opt`, `win-arm64-ffx` runtime, no
  `amd_fidelityfx_vk.dll`, `port_build = "win-arm64-vk-opt"`, ARM64 Visual C++
  runtime, `README.arm64.txt`) as `out\release\RinkSide-<version>-arm64.zip` and
  `rinkside-setup-arm64.exe`.
- **The menu gate (`menugate.ps1`) is stale for this tree**: it reads `[HZ]`
  lines that no ARM64 source file or executable contains. Menu frame times
  from its own log are healthy (`[nhl-vk-fps] frame_ms` median 11.05 ms,
  `max_ms` median 18.50 ms).
- **`ffmpeg.exe` in the payload and install is the x64 binary** (runs under
  Windows 11 ARM64 emulation; the VP6 bridge was not exercised on ARM64).

### Known issues (playtest)

Observed in playtest. These are known issues for the beta, not blockers for
the rest of the port.

- **Some cutscenes show broken character models.** Some cutscene sequences
  render messed-up character models. Cause not yet known.
- **The referee sometimes does not come in close enough to the centre dot
  for the puck drop.** A scripted-cutscene glitch, not gameplay. Cause not
  yet known.
- **The puck and some physics movement feel off in play.** Open item. The
  game runs uncapped (70-85 fps) while the simulation was authored for the
  console's 60 Hz tick, which is the current lead; the quick test is
  `NHL_FPS_CAP` or the FPS cap setting set to 60. Not yet confirmed.

## Build

The build uses the same ReXGlue SDK pin as the x64 port
(`bd9b51918faa71f962fa38af6d5f744af9aba2ce`) with the `tools/sdk/*.patch`
stack applied, plus `tools/sdk/rexglue-arm64.patch` for the ARM64 SDK edits.

### Requirements

- Windows 11 ARM64 with Visual Studio 2022 and the C++ ARM64 workload
  (`vcvarsarm64.bat`).
- Standalone LLVM/clang 22 at `C:\Program Files\LLVM\bin` (the scripts
  prepend it to `PATH`; clang targets `aarch64-pc-windows-msvc` on this host,
  and lld is used for ThinLTO).
- CMake and Ninja.
- The Vulkan SDK for Windows ARM64 (LunarG 1.4.363.0 tested). `_env_arm64.bat`
  honors `VULKAN_SDK`, else uses a directory under `%USERPROFILE%\VulkanSDK\*`
  or `C:\VulkanSDK\*`. On the test machine the LunarG ARM64 installer needed
  elevation and rolled back; the SDK was extracted from its 7z archives into
  `C:/Users/carte/VulkanSDK/1.4.363.0`.
- The SDK checkout at the pin with the patch stack applied:
  `powershell -ExecutionPolicy Bypass -File tools\build\setup_sdk.ps1`
  (the ARM64 patch is applied last; see [What changed](#what-changed)).
- `out/game/default.xex`, a copy of your own dumped `default.xex`
  (sha256 `d818eb15775c1fee34b057b0fc494b211535d07123230ee45bd7d40991c55624`),
  for codegen.
- An existing install or game data folder (for example
  `C:\Games\NHL Legacy\game`).

### Steps

Run from the repository root in `cmd.exe`. SDK-only changes do not need a
game rebuild; game-only changes do not need an SDK rebuild, but the game
loads `rexruntime.dll` at runtime, so copy the new DLL too.

1. Configure the SDK (only if
   `third_party\rexglue-sdk\out\build\win-arm64-ffx\CMakeCache.txt` is
   missing):

   ```bat
   cmd.exe /c "tools\build\arm64\_sdk_configure_arm64.bat"
   ```

   This configures Ninja Multi-Config with clang `-march=armv8-a -flto=thin`,
   lld, `-DREXGLUE_ENABLE_FIDELITYFX=OFF`, and install prefix
   `third_party\rexglue-sdk\out\install\win-arm64-ffx`.

2. Build and install the SDK (incremental after SDK edits, ~35-95 s):

   ```bat
   cmd.exe /c "tools\build\arm64\_sdk_build_install_arm64.bat Release"
   ```

   Without `Release` it also builds and installs RelWithDebInfo.

3. Run codegen (only if `generated/` is missing; ~19 s):

   ```bat
   cmd.exe /c "third_party\rexglue-sdk\out\install\win-arm64-ffx\bin\rexglue.exe codegen nhllegacy_manifest.toml"
   ```

4. Configure the game (only if
   `out\build\win-arm64-vk-opt\CMakeCache.txt` is missing):

   ```bat
   cmd.exe /c "tools\build\arm64\_game_build_arm64.bat configure"
   ```

   **Never pass `configure` unless the cache is missing or you are asked.**
   One wrong `-D` dirties ~1100 edges and costs a 25-37 min relift instead of
   a ~15-30 s incremental rebuild.

5. Build the game (incremental ~20-30 s; cold ~25+ min, ThinLTO link ~4 min):

   ```bat
   set CMAKE_BUILD_PARALLEL_LEVEL=6 && cmd.exe /c "tools\build\arm64\_game_build_arm64.bat"
   ```

   Output: `out\build\win-arm64-vk-opt\nhllegacy.exe`.

6. Stage into the run directory:

   ```bat
   copy /Y out\build\win-arm64-vk-opt\nhllegacy.exe out\run-arm64\
   copy /Y third_party\rexglue-sdk\out\install\win-arm64-ffx\bin\rexruntime.dll out\run-arm64\
   ```

   `out\run-arm64\` holds `nhllegacy.exe`, `rexruntime.dll`,
   `tunables_schema.tsv`, a `game` junction to the install's `game\`, and
   `logs\`.

7. Run it with isolated user data:

   ```bat
   out\run-arm64\nhllegacy.exe --user_data_root=C:/Users/<you>/rinkside-arm64/out/user-arm64
   ```

   The launcher passes `--user_data_root` and its own environment instead.

### Launcher

The launcher workspace (`launcher/`, Tauri 2) builds natively for
`aarch64-pc-windows-msvc`:

- Rust 1.100.1 (`rustup update stable`; the workspace requires 1.92 or
  newer). `ring 0.17.14` forces `clang` on Windows AArch64, so put
  `C:\Program Files\LLVM\bin` on `PATH` first; no vcvars is needed once
  clang is on `PATH`.
- `powershell -ExecutionPolicy Bypass -File launcher\build.ps1` builds
  `rinkside.exe`, `rinkside-setup.exe` and `nhl-legacy-builder.exe` into
  `launcher\target\release\`. The test step exits 1 on the empty
  `rinkside-setup` harness (see [Known open](#known-open)); run
  `cargo test --release --workspace -q --exclude rinkside-setup` for the 34
  real tests.
- `launcher/core/src/launch_diagnosis.rs` carries the ARM64 fix
  (`CONTEXT_CONTROL_ARM64`/`Pc` rewind and the 4-byte `BRK #0xF000` DLL-entry
  breakpoint).

## Release

A release tag (`v<version>`, or Actions > Release > Run workflow) runs
`.github/workflows/release.yml`: the x64 `release` job builds and publishes the x64
release, and the `arm64` job builds the ARM64 release with the same version, publishes
it to the ARM64 update channel (`/updates/arm64`) and attaches
`RinkSide-<version>-arm64.zip` and `rinkside-setup-arm64.exe` to the same GitHub
release. No manual ARM64 rebuild or upload is needed.

The `arm64` job runs on the same self-hosted runner as the x64 job (`nhl-release`),
after it (`needs: release`), so the ARM64 channel is never ahead of the x64 manifest
the server's release gate checks and a failed x64 release publishes nothing. It checks
out into its own `arm64\` workspace so its `generated\` and `third_party\` links do
not touch the x64 job's. It cross-compiles the ARM64 launcher, runs the host tests and
offline update rehearsal, then `tools/release/release_arm64.ps1 -Version <version>`
links `generated\` and `third_party\` from `NHL_DEV_TREE_ARM64`, builds, packages,
validates the produced ARM64 binaries, and publishes the ARM64 channel.

### ARM64 inputs for the shared release runner

The existing x64 release runner also performs the ARM64 cross-compile. It needs:

- Visual Studio 2022 with the C++ ARM64 workload (`vcvarsarm64.bat`) and the ARM64
  VC redist (`VC\Redist\MSVC\*\arm64\Microsoft.VC143.CRT`).
- Standalone LLVM/clang 22 at `C:\Program Files\LLVM\bin` (the game build and `ring`
  in the launcher build).
- CMake and Ninja on PATH.
- The ARM64 Vulkan SDK (LunarG 1.4.363.0) under `%USERPROFILE%\VulkanSDK\*` or
  `C:\VulkanSDK\*`, or `VULKAN_SDK` set.
- Rust stable (1.92+) with `cargo` and the `aarch64-pc-windows-msvc` target.
- Git for Windows (Git Bash) and Python 3 (the offline update rehearsal uses both).
- An ARM64 development checkout (`NHL_DEV_TREE_ARM64`) holding `generated\` (the ARM64
  generated code from the ARM64 SDK's `rexglue.exe codegen nhllegacy_manifest.toml`)
  and `third_party\` with `third_party\rexglue-sdk` at the release commit's pin +
  patches, built and installed for ARM64 (`out\build\win-arm64-ffx`,
  `out\install\win-arm64-ffx`; `_sdk_configure_arm64.bat` and
  `_sdk_build_install_arm64.bat Release`).
- An earlier release's `payload\` folder (`NHL_BASE_PAYLOAD`: `manifest.toml`,
  `ffmpeg.exe`, `ffmpeg-LICENSE.txt`, `tunables_schema.tsv`, `extractor\*`).
`tools\deploy\setup_runner.ps1 -DevTreeArm64 <ARM64 development checkout>` writes
`NHL_DEV_TREE_ARM64` into the existing runner's `.env`. The ARM64 checkout keeps its
own `out\` between runs; allow about 5 GB free for the first cold build.

## Install

### Option A: the launcher's Install tab (ARM64 payload)

Put an ARM64 payload in `launcher\target\release\payload\` beside
`rinkside.exe` and `nhl-legacy-builder.exe`. The payload is the 0.36.4
release payload's non-game files (`ffmpeg.exe`, `ffmpeg-LICENSE.txt`,
`tunables_schema.tsv`, `amd_fidelityfx_vk.dll`,
`extractor\{extract_big_cli.exe,quickbms.exe,fightnight.bms}`) with
`nhllegacy.exe` and `rexruntime.dll` replaced by the ARM64 builds from
`out\run-arm64\`, and `manifest.toml` updated:

- `port_build = "win-arm64-vk-opt"`
- `port.exe_sha256` = the ARM64 `nhllegacy.exe` SHA-256
- keep `version = "0.41.0"`, `sdk_version = "0.8.1"`, `runtime_dll =
  "rexruntime.dll"` and the `[xex]` pin unchanged.

A tested helper script, `make_arm64_payload.ps1` (kept with the port's
ARMN-214 handoff notes), does this and refuses a non-ARM64 `nhllegacy.exe` or
`rexruntime.dll`. The manual equivalent is to copy the release payload
directory, replace the two binaries, and edit `manifest.toml`.

Then start `rinkside.exe`, open **Install**, choose your `.iso` and the
install folder, and click **Install** (or **Install again** over an existing
install). The builder copies the disc (~6 GB, ~2 min), copies the payload
(~10 s), and unpacks the 13 `.big` archives (~9 min). Do not start the game
while the Install tab is working: a mid-install launch crashed with
`0xC0000409` "graphics device lost" while the archive extractor saturated
the disk.

### Option B: copy over an existing install

Copy `nhllegacy.exe` and `rexruntime.dll` from `out\run-arm64\` into the
install folder (for example `C:\Games\NHL Legacy`). Keep the x64 binaries
backed up if you want to go back (`nhllegacy_x64.exe.bak`,
`rexruntime_x64.dll.bak`). Leave `amd_fidelityfx_vk.dll` as it is; it is the
x64 DLL and the ARM64 build does not load it.

Verify the binaries are ARM64: PE machine `0xAA64` (`dumpbin /headers`, or
`peinfo.ps1` in the ARMN-214 handoff).

### Launcher configuration

`%APPDATA%\NHLLegacyOnline\launcher.json` holds `install_dir`, `server`,
`auto_update` and the other launcher settings. `auto_update` defaults on: the
ARM64 launcher updates from the server's ARM64 channel.

### Updater and online play

With `payload/manifest.toml` present the launcher reports RinkSide 0.41.0
(the manifest's `[tool] version`) and `packaged_release()` is true. The
server's `/api/game-ticket` only issues a ticket to the newest release, so
the payload manifest's version must match the server's newest release
(0.41.0) for online play; an older manifest version gets a 426 "outdated".
The ARM64 launcher updates from `/updates/arm64/manifest.json`
(`updater::channel()` returns `/updates/arm64` on `windows-aarch64`,
`SERVER_UPDATES = true` in `launcher/core/src/updater.rs`): the ARM64 channel
carries the ARM64 game program and runtime, so it never overwrites the ARM64
game with the x64 payload of `/updates`. `tools/deploy/publish_update.ps1
-Platform arm64` publishes that channel. A server with no ARM64 manifest yet
returns 404 and the launcher simply reports up to date.

The launcher's first **Play offline** sync downloads the roster and art
packs into `<install>\game\_mods` (~7.4 GB, 439 chunks, ~8 min on a fresh
install).

## What changed

Two commits on `win-arm64` on top of v0.33.16 (`b18d6e2`), plus the SDK
patch.

### `c4254c2` — native win-arm64 build scripts, ARM64 diagnostics guards, launcher ARM64 fix, opt-in renderer trace

- `tools/build/arm64/{_env_arm64,_sdk_configure_arm64,_sdk_build_install_arm64,_game_build_arm64}.bat`:
  the ARM64 build drivers (`vcvarsarm64`, clang `-march=armv8-a -flto=thin`,
  lld, Ninja Multi-Config SDK `win-arm64-ffx`, game `win-arm64-vk-opt`).
- ARM64 branches in `shared/diagnostics/{audio_probe,cp_prof,cpu_sampler,crash_report,dev_watch,hang_watchdog}.cpp`
  and `shared/media/vp6_hooks.cpp` so the diagnostics build and run on
  aarch64 (crash reports, hang watchdog, CPU sampler, watchpoints).
- `launcher/core/src/launch_diagnosis.rs`: ARM64 thread-context rewind
  (`CONTEXT_CONTROL_ARM64`, `Pc`) and the 4-byte `BRK #0xF000` DLL-entry
  breakpoint replacing the x64 `CONTEXT_CONTROL_AMD64`/`Rip` and 1-byte
  `0xCC`.
- `shared/renderer/core/nhl_vk_backend.cpp`: opt-in `NHL_PERF_TRACE=1`
  `[nhl-wait]` trace (default off).

### `8aa71c0` — single-pass on by default, present-ahead 2, OOM guards

- **Single-pass scene rendering** (`shared/renderer/core/nhl_vk_backend.{cpp,h}`),
  default on; `NHL_SINGLE_PASS=0` (also `false`/`no`/`off`) disables it; the
  live `sp=0|1` diag token overrides both. Ported from
  puckhead73/nhl-legacy-recomp PR #20. The game draws the 720p scene twice
  as 640-wide 2xMSAA halves (pass A and an identical pass B); single-pass
  skips pass B's non-copy draws and widens pass A to the full 1280x720 1x
  surface (pitch 1280, depth base 720), folds pass B's resolves onto the
  right half, and turns the 4x-aliased half-surface clears into pitch 640 /
  4x / 640x360 scissor clears. It skips ~25-30% of guest draws; the scene
  loses its 2x vertical MSAA (use supersampling for AA). `NHL_VK_PASS_TRACE=1`
  logs `[nhl-sp-trace]` configs and `[nhl-sp]` counters; `[nhl-vk-fps]`
  gained `sp_skip=`.
- **`NHL_PRESENT_AHEAD` default 2, ARM64 only** (x64 keeps 1; the env override is clamped to
  at least 1; the live `ahead=N` diag token overrides it).
- **OOM guards sites 9-13** (`tools/codegen/guard_patch_sites.py`,
  `shared/runtime/guard_patches.cpp`, `shared/runtime/guard_patched.gen.cpp`):
  skip the report writer and null vtable call when the report buffer
  allocation fails (site 9), return early from the report writer when the
  GlobalPP heap has under 1 MB free (site 10), null-array guards in the
  crowd-placement state machine keeping its one-state-per-frame pace (site
  11), render-thread seat-path null guards (site 12), and stamp-copy
  pointer/length/stride validation (site 13). No game logic changes on
  healthy runs.
- **CPU sampler extensions** (`shared/diagnostics/cpu_sampler.{cpp,h}`):
  guest symbols via `PPCFuncMappings`, module detection, waiting threads
  with stacks, a stack scan (`ScanStack`), and `NHL_CPU_SAMPLE_TRIGGER=<fps>`
  to start sampling when fps stays below the trigger for two consecutive
  seconds in gameplay (stopping early once fps recovers above 1.5x).

### SDK edits (`tools/sdk/rexglue-arm64.patch`)

Applied by `tools/build/setup_sdk.ps1` after the existing patch stack (it
stacks on the same files, so it is appended last and verified against the
whole list on a clean `bd9b5191` checkout):

- `src/core/exception_handler_win.cpp`: ARM64 `ExceptionHandlerCallback`
  context copy and writeback (X/Sp/Pc/Cpsr/Fpsr/Fpcr/V).
- `src/system/xex_module.cpp`: include `<windows.h>` before `pe_image.h` on
  `_WIN32` (ARM64 simde pulls in `winnt.h`, which otherwise redefines the PE
  structs).
- `src/graphics/vulkan/command_processor.cpp`: `DrainSubmissions()` before
  the blocking `vkWaitForFences` in `CheckSubmissionFenceAndDeviceLoss`
  (when not on the submission worker). The async-submit worker pushes the
  fence before `vkQueueSubmit` has run, and the Adreno driver hangs on that
  wait; also logs the `VkResult` in the error message, and adds the
  `NHL_PERF_TRACE=1` `[vk-cp]` fence timing.
- `src/ui/vulkan/vulkan_presenter.cpp`: assign
  `swapchain_effect_pipeline.swapchain_format = paint_context_.swapchain_render_pass_format`
  after `CreateGuestOutputPaintPipeline` (it was never assigned, so the
  guest output paint pipeline was destroyed and recreated on every paint;
  on Adreno `vkCreateGraphicsPipelines` costs ~5-16 ms), and adds the
  `NHL_PERF_TRACE=1` `[vk-paint]` timing.
- `src/ui/presenter.cpp`: `ForceUIThreadPaintTick()` unlocks
  `dxgi_ui_tick_mutex_` and calls `dxgi_ui_tick_signal_condition_.notify_all()`
  so a guest swap wakes a UI thread already waiting in
  `WaitForUITickFromUIThread()` instead of waiting for the next DXGI vblank
  tick.
- `src/system/xthread.cpp`: `XThread::AllocateStack` makes the high guard
  page read-only (`kMemoryProtectRead`) instead of no-access; the low guard
  page stays no-access. Guest stack walkers read the trampoline frame's back
  chain at `stack_base_`; the 0xBE stack fill is unaligned, so the walker
  stops on its alignment check instead of faulting. Also flips
  `ignore_thread_affinities` from `true` to `false` (line 43): with the
  default `true`, `XThread::SetActiveCpu` never pins and the whole game
  collapses onto one host CPU (all 11,994 in-gap ETW samples on CPU 4,
  1.00 core of 12), giving periodic stalls; with `false` each guest thread
  is pinned to `1 << cpu_index` (CPUs 0-5) and no variable is needed. ARM64
  only: on x64 pinning halves the frame rate and causes freezes, so
  `rexglue-x64-free-threads.patch` turns it off there.
- `src/codegen/builders/system.cpp`: PPC `lwsync`/`sync`/`eieio` now emit
  ARM64 fences (`std::atomic_thread_fence(std::memory_order_acq_rel)` /
  `seq_cst`; upstream `bd833a2a`). They were x86 no-ops, so the guest's
  lock-free sim/render handoffs had no barriers on ARM64 (504 sites in 273
  generated functions). Re-run codegen after applying.
- `src/graphics/vulkan/pipeline_cache.{h,cpp}` + `command_processor.cpp`:
  pipeline-creation stall fix. `EndSubmission()` no longer waits on
  `creation_completion_event_`; placeholder pipelines are removed;
  `ConfigurePipeline` queues the real VS+PS pipeline asynchronously and a
  pending entry returns null so draws/presentation are skipped until the
  creation thread publishes it. `REX_VK_PIPELINE_LOG=1` logs
  `[vk-pipeline] new async=1 cp_thread_ms=…` / `created async=1 ok=… ms=…`.
- `include/rex/ui/vulkan/wait_trace.h` (new) + `submission_tracker.h`,
  `vulkan_submission_tracker.cpp`, `presenter.h`, `vulkan_presenter.cpp`,
  `command_processor.cpp`: `NHL_PERF_TRACE=1` `[vk-wait]` per-call-site wait
  counters (13 sites) and `[vk-guestout]` guest-output size-change logs.

FidelityFX is disabled at configure time (`-DREXGLUE_ENABLE_FIDELITYFX=OFF`
in `_sdk_configure_arm64.bat`), not by a source patch.

## Environment variables

All names are read in the code listed. Set them before launching the game.

| Env var | Effect | File |
|---|---|---|
| `NHL_SINGLE_PASS` | Single-pass scene rendering; default on. `0`, `false`, `no` or `off` disables it. The live `sp=0\|1` diag token overrides it | `shared/renderer/core/nhl_vk_backend.cpp`, `nhl_vk_backend.h` |
| `NHL_VK_PASS_TRACE` | `1`: log `[nhl-sp-trace]` (first 16 distinct half-surface register configs) and the 1 Hz `[nhl-sp]` counters | `shared/renderer/core/nhl_vk_backend.cpp` |
| `NHL_PRESENT_AHEAD` | Max guest swaps not yet shown before the command processor waits; default 2 (x64: 1), minimum 1. The live `ahead=N` diag token overrides it | `shared/renderer/core/nhl_vk_backend.cpp`, `nhl_present_pacing.h` |
| `NHL_PERF_TRACE` | `1`: once a second `[nhl-wait]` (game `WaitForPresenter`), `[vk-paint]` (SDK presenter paint) and `[vk-cp]` (SDK command-processor fence waits). Off by default | `nhl_vk_backend.cpp`, SDK `vulkan_presenter.cpp`, `command_processor.cpp` |
| `NHL_VK_DIAG_FILE` | `<path>`: re-read about once a second; tokens `addr=<hex> dims=<w>x<h> blend alphatest dxt3 noatoc log perf=<bits> crowd=<0..2> sp=0\|1 ahead=N` | `shared/renderer/core/nhl_vk_backend.cpp` |
| `NHL_CPU_SAMPLE` / `NHL_CPU_SAMPLE_SECONDS` / `NHL_CPU_SAMPLE_STACKS` / `NHL_CPU_SAMPLE_TRIGGER` | Built-in CPU sampler: delay seconds / window seconds (default 20) / thread-name substrings to record stacks for (default `GPU Commands`) / start when the reported fps stays below `<fps>` for two consecutive seconds in gameplay instead of the delay, and stop early once fps recovers above 1.5x the trigger | `shared/diagnostics/cpu_sampler.cpp` |
| `NHL_GPU_POLL_SLEEP` | `0` keeps the pause-only spin in the D3D GPU wait poll (`sub_827E2BC8`); default spins 50 us then sleeps 100 us between polls | `shared/performance/frame_pacing.cpp` |
| `NHL_FRAME_LIMITER` | `0` caps by the vblank again instead of the frame limiter (default on) | `shared/performance/frame_pacing.cpp` |
| `NHL_FPS_CAP` | `<fps>` or `-1`: guest frame-rate cap (overrides the saved `fps_cap` setting); `0` = Console (60 fps in play, 30 in menus) | `shared/performance/frame_pacing.cpp` |

Two diagnostic arms avoided the jersey-select hang before the SDK fix:
`NHL_VK_NO_READBACK=1` (readback resolve disabled; reached a match at
~35-47 fps) and `REX_VK_ASYNC_SUBMIT=0` (inline submission). Both are
diagnostic, not recommended configurations.

## Diagnostics

- Logs: `<install>\logs\nhllegacy_NNN.log` (or `out\run-arm64\logs\`). The
  useful lines are `[nhl-vk-fps]` (fps, frame_ms, p50/p99, draws/frame,
  `sp_skip`), `[nhl-present]` (back-pressure and presented fps), `[nhl-sp]`,
  `[nhl-wait]`, `[vk-paint]`, `[vk-cp]`, `[nhl-vk-hitch]` (frames >= 50 ms),
  `[hang]` and `[cpu-sample]`.
- Crash reports: `logs\crash_<UTC>.txt` (ARM64 registers X0-X28/Fp/Lr/Sp/Pc/Cpsr
  and stack Pc/Lr). Hang reports: `logs\crash_<UTC>_hang.txt` ("no new game
  frame for 10.0 s").
- To catch a stall cluster, run with
  `NHL_PERF_TRACE=1,NHL_CPU_SAMPLE_TRIGGER=25,NHL_CPU_SAMPLE_SECONDS=12,NHL_CPU_SAMPLE_STACKS="XThread;GPU Commands;Render"`.
  The sampler writes `cpu_samples.txt` in the working directory.
- Bring the game window to the foreground before quoting pacing: unfocused
  windows are throttled by Windows/DWM (`focus=0` in `[nhl-present]`;
  ARMN-212 measured unfocused gameplay median 27.7 fps against 45.9 focused).
- The startup line `[error] [fs] ResolvePath(update:\) failed - device not
  found` is pre-existing and harmless.
- Controller remap: `nhl_enhancements.ini` beside `nhllegacy.exe` can carry
  `pad_remap=...` (for example `B,Y,A,X,...`, A->B, B->Y, X->A, Y->X). The
  game log prints `[pad] advanced controller settings: ... remap [...]`;
  scripted pads must press the mapped button.
- Pipeline cache: `<user_data_root>\cache\shaders\shareable\454109EC.xsh`
  and `454109EC.fbo.vk.xpso`, written during a run and precompiled at the
  next startup on the "Vulkan Pipelines" threads.

## Verification

The measurements behind this page come from the port's ARMN-211 to ARMN-220
investigation threads (logs, renders and handoffs kept with the port's
working notes, outside this repository). The deterministic bench profile is
`tools/e2e/bench_playnow.ps1` (seed 1, warm shader cache, focused, 45-60 s
windows). Pacing rows quote median, p10 and the count of seconds below 25
fps; the stall clusters are stochastic, so a single short run can miss them.
