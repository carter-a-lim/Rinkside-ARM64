# Probes, diagnostics and dev tooling (src/)

This area is the set of host-side diagnostic hooks and dev tools in `offline/`, `online/client/` and `shared/` that exist to investigate the recompiled
game: guest thread pacing, camera state, score location, audio mixing, VP6 movie decoding, CPU hot spots, hardware
write watchpoints, tunable registry dumps, and the logging and crash-report machinery. Almost all of it is off
unless an `NHL_*` environment variable is set, and almost all of it is a pass-through hook around the recompiled
guest function it observes (`__imp__sub_XXXXXXXX`). It is not shipped behaviour: the player-facing fixes live in
other files (see [simulation-and-netplay.md](simulation-and-netplay.md), [frontend-and-assets.md](frontend-and-assets.md)).
The complete table of every `NHL_*` environment variable the game reads is in [env-vars.md](env-vars.md).

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Which guest threads wait / sleep / yield / arm timers, and where from | `shared/diagnostics/thread_probe.cpp` (`NHL_THREAD_PROBE=1`, writes `thread_probe.txt`) |
| Find where the game keeps the match score (scan guest memory) | `online/client/diagnostics/score_probe.cpp` (`NHL_SCORE_PROBE=1|2`) |
| Camera director orientation byte +458/+459/+461 and camera state +833 | `shared/diagnostics/camera_probe.cpp` (`NHL_CAM_PROBE=1`, `NHL_CAM_FORCE`) |
| Per-thread hot functions without an external profiler | `shared/diagnostics/cpu_sampler.cpp` (`NHL_CPU_SAMPLE`, writes `cpu_samples.txt`) |
| Which guest function writes an address (hardware watchpoint) | `shared/diagnostics/dev_watch.cpp`, `nhl::dev::StartWatch` (`NHL_WATCH`) |
| Which code reads a menu label | `shared/diagnostics/dev_watch.cpp` (`NHL_WATCH_TEXT`) |
| Where is a guest thread blocked (call chain sampler) | `shared/diagnostics/dev_watch.cpp`, `StartSample` (`NHL_SAMPLE=<ms>`) |
| Guest call chain from inside a hook | `nhl::dev::GuestCallers(max)` in `shared/diagnostics/dev_watch.cpp`; `LogGuestStackHere` in `shared/media/vp6_hooks.cpp` |
| Access-violation call chains to a file | `shared/diagnostics/dev_watch.cpp`, `OnAccessViolation` (`NHL_CRASH_STACK=1`, writes `crash_stack.txt`) |
| Robotic-audio investigation probes, mix dump to WAV | `shared/diagnostics/audio_probe.cpp` (`NHL_AUDIO_*`, `NHL_MIX_DUMP`, `NHL_VOICE_DUMP`, ...) |
| VP6 (EA boot movie) codec RE taps | `shared/media/vp6_hooks.cpp` (`NHL_VP6_*`) |
| Front-end ActionScript `trace()` lines | `shared/frontend/apt_trace.cpp`, hook of `sub_833FBEA0` (`NHL_APT_TRACE=1`) |
| SIGABRT guest-context tap (`nullcall_ctx.txt`) | `shared/diagnostics/diag_hooks.cpp`, `AbortContextTap` (installed at static init; superseded by `crash_report.cpp` when that is installed, see "crash_report") |
| Player crash reports (`logs/crash_<UTC>.txt`) | `shared/diagnostics/crash_report.cpp`, `nhl::crash::Install` |
| Player freeze reports (`logs/crash_<UTC>_hang.txt`, every thread's stack) | `shared/diagnostics/hang_watchdog.cpp`, `nhl::hang::Start` |
| Menu latency / pacing event log | `shared/diagnostics/menu_probe.cpp`, `shared/diagnostics/menu_probe.h` (`NHL_MENU_PROBE`) |
| Online match loading stalls before the first A tick | `online/client/netplay/versus_repeat.cpp`, `sub_828AD300`: `[match-load]` stage/pass/wait log, enabled during online-game loading; unchanged native gate result, ten-second wait updates |
| Engine tunable (`gXxx`) catalog and live values | `shared/gameplay/tunable_registry_dump.h` (`NHL_DUMP_TUNABLES`, `NHL_DUMP_TUNABLES_RUNTIME`) |
| Overall-rating weight dump, guest image dump, anim scan | `shared/app/nhllegacy_app.h` `LaunchModule` (`NHL_DUMP_OVERALL_WEIGHTS`, `NHL_DUMP_IMAGE`, `NHL_ANIM_DECODE`) |
| Favourite-team TV tile bridge + trace | `shared/frontend/favorite_team_probe.cpp` (`NHL_FAVORITE_TILE_TRACE`) |
| Scripted controller for unattended runs | `shared/diagnostics/dev_pad.cpp` (`NHL_DEV_PAD`), see "Related dev tooling" below |
| Every `NHL_*` env var | [env-vars.md](env-vars.md) |
| Where logs go and how to raise the level | "Logs" section below |

## Common facts

- Build: `shared/diagnostics/thread_probe.cpp`, `menu_probe.cpp`, `camera_probe.cpp`, `dev_watch.cpp`, `audio_probe.cpp`,
  `cpu_sampler.cpp`, `score_probe.cpp`, `crash_report.cpp` and the other sources of the `if(NHLLEGACY_VULKAN_BACKEND)`
  block of `CMakeLists.txt` (roughly lines 124-327) are compiled only when the Vulkan backend option is on. The
  option defaults to `OFF` in `CMakeLists.txt`; the build scripts (`tools/build/_build_vk_opt.bat`,
  `tools/build/_build_vk_pgo.bat`, `tools/build/_game_ffx_build.bat`, ...) pass `-DNHLLEGACY_VULKAN_BACKEND=ON`.
  `shared/diagnostics/diag_hooks.cpp`, `shared/frontend/favorite_team_probe.cpp`, `shared/media/vp6_bridge.cpp`, `shared/performance/cpu_affinity.cpp` and
  `shared/media/anim_decode.cpp` are in `NHLLEGACY_SOURCES` and always compiled.
- One hook per guest function: a recompiled function `sub_XXXXXXXX` can be overridden by only one translation unit
  (`online/client/diagnostics/probe.h` says "A guest function takes one hook"). That is why several probes hook through other
  files: `camera_probe.cpp` is called by `shared/gameplay/camera_director_lock.cpp` and `shared/gameplay/shootout_camera.cpp`;
  `thread_probe.cpp` and `score_probe.cpp` are driven by the `VdSwap` hook in `online/client/netplay/netplay_hooks.cpp`.
- Hook styles: `extern "C" REX_FUNC(sub_XXXXXXXX)` with `REX_EXTERN(__imp__sub_XXXXXXXX)` calling through, and
  `REX_HOOK_RAW(name)` (used for kernel imports `__imp__KeWaitForSingleObject` etc. and some `sub_` functions).
- Guest memory is big-endian: `REX_LOAD_U32(addr)` byteswaps; probes read `base + guest_addr` (plus
  `REX_PHYS_HOST_OFFSET(addr)` for physical addresses).
- Output files are written to the process working directory unless noted.
- Lockstep sensitivity: nothing here is meant to change simulation state. Hooks that do change behaviour
  (experiments) are called out in each section: `NHL_CAM_FORCE`, `NHL_AUDIO_CUBIC`, `NHL_AUDIO_SEGFIX`,
  `NHL_VP6_TESTPAT`, `NHL_VP6_BRIDGE`. Audio and movie changes are host presentation only; `NHL_CAM_FORCE` changes the
  camera director's end orientation, which the sim thread also touches (see `shared/gameplay/camera_director_lock.cpp`,
  `online/client/netplay/sim_camera_gate.cpp`), so do not use it in online play.

## Logs

- The runtime logger is the SDK's (`rex/logging.h`, spdlog underneath). The game uses `REXLOG_INFO`, `REXLOG_WARN`,
  `REXLOG_ERROR` (about 570 / 96 / 85 uses in `offline/`, `online/client/` and `shared/` and `shared/renderer/`), plus one `REXKRNL_INFO` / `REXKRNL_WARN`
  pair in `shared/diagnostics/diag_hooks.cpp` and `REX_FATAL` (ends in `abort()`). Lines carry a bracketed tag by convention, e.g.
  `[netplay]`, `[nhl-vk]`, `[cpu-sample]`, `[watch]`, `[audio-gain]`, `[apt]`, `[cam-probe]`, `[score-probe]`,
  `[favorite-tile]`; grep for the tag of the area.
- Log file: the SDK flag `--log_file <path>` (used by every script in `tools/`, e.g. `tools/e2e/menu_bench.ps1`,
  `tools/e2e/online_local.ps1`) and `--log_level <level>` (`documentation/reference/nhl12-decomp-reference/recompilation/rexglue-runtime.md`
  shows `--log_level debug`). Without `--log_file` the dev builds write `logs/nhllegacy_NNN.log` next to the exe
  (`documentation/archive/codex-onboarding.md`: "NNN increments per launch"). The launcher's "Report a problem" button uploads the
  newest `*.log` in `<install>/logs` (last 3 MiB) to `/api/reports` (`App::newest_game_log` in `launcher/app/src/app.rs`).
- Env override of the level: `NHL_LOG_LEVEL=debug|trace` (set in `OnPreSetup` of `shared/app/nhllegacy_app.h`): sets the
  `log_level` cvar and `rex::SetAllLevels(spdlog::level::from_str(...))` on all live categories, because the logger
  tree already exists when the cvar is applied. Comment there: surfaces the texture cache's per-texture create/load
  actions. REXLOG levels follow spdlog: trace, debug, info, warn, error (values accepted are whatever
  `spdlog::level::from_str` accepts; (unknown) beyond that).
- Flushing: `OnPostInitLogging` in `shared/app/nhllegacy_app.h` sets `logger->flush_on(spdlog::level::warn)` and
  `spdlog::flush_every(1 s)` because the SDK default flushed after every info line (about 20 us on the logging
  thread, including the sim and GPU threads). A crash flushes the log after the crash report is written
  (`FlushLog` in `shared/diagnostics/crash_report.cpp`, on another thread, waits at most 500 ms).
- Early output that predates the logger uses `std::fprintf(stderr, ...)` with tags such as `[nhl-affinity]`,
  `[nhl-timer]`, `[tunables-rt]`, `[img-dump]`, `[anim-scan]`, `[ovr-rt]`.
- Probe-specific files (not the log): see the output-file table at the end of this document.

### crash_report (`shared/diagnostics/crash_report.cpp`)

- Installed by `nhl::crash::Install(guest_base)` from `OnPreLaunchModule` in `shared/app/nhllegacy_app.h` (together with
  `nhl::dev::StartWatch`). Idempotent. `NHL_CRASH_REPORT=0` skips installation.
- Handles: `SetUnhandledExceptionFilter(OnUnhandled)` (runs after the runtime's own vectored handlers for
  guest/graphics memory traps) and `std::signal(SIGABRT, OnAbort)` (covers `REX_FATAL`, `std::terminate`, pure virtual).
  The process still dies; the filter only writes.
- Output: `logs/crash_YYYYMMDD-HHMMSS.txt` (UTC) in `<exe dir>\logs`. Contents: `RinkSide crash report`,
  `version:` (from `NHL_RINKSIDE_VERSION`, else `?`), `online:` yes/no (`NHL_ONLINE` set), UTC time, thread id and
  name, exception code and name (`CodeName`), where it happened (`exe+0x...` plus `sub_XXXXXXXX+0xOFFSET` from the
  generated `PPCFuncMappings` table; `(near sub_...?)` when the host function does not start exactly at a guest
  entry), access-violation read/write address and its guest address, host registers, then up to 64 stack frames
  (`AddStack`, `RtlVirtualUnwind`, `.pdata` only, so no PDB needed). An abort on a guest thread also writes a
  `guest:` block: `last_indirect_target` (the address a "Call to invalid or unregistered function" called), ctr,
  r1, r3-r6 and r27-r31. `lr` there is only the last one generated code stored, not the failing `bctrl`'s: map the
  stack's `exe+0x...` offset to its guest site instead (the generated x64 loads the guest return address as a
  constant right before each call, e.g. `leaq -0x5d5d0574(%r13)` = 0x82A2FA8C).
- Constraints stated in the file: in a crashed process it uses no heap and no logging library, only a 48 KiB static
  buffer (`g_buf`), `snprintf` and `WriteFile`; the header is written before the stack walk so a second fault
  while unwinding still leaves the cause on disk.
- Test: `NHL_CRASH_TEST=<seconds>` starts a thread that calls `PPCFuncMappings[0].host` with a bad context after
  that long (a fault inside generated code, to check the report path on a rig).
- Graphics device lost: the runtime ends the game with `rex::FatalError` (abort) on its "GPU Submission" thread when
  Vulkan reports the device lost (a GPU driver reset). An abort on that thread adds `cause: graphics device lost ...`
  to the report and then shows the player a message box (update the driver, lower Render resolution / supersampling,
  close GPU overlays) instead of the game just vanishing. `NHL_CRASH_NO_DIALOG=1` skips the box;
  `NHL_CRASH_TEST_GPU=<seconds>` aborts on a thread named "GPU Submission" after that long (check of both).
- The launcher uploads new crash files to `/api/reports` and marks them sent (per the file header; the upload code
  is documented in [../launcher-and-release.md](../launcher-and-release.md)).
- Related older tap: `shared/diagnostics/diag_hooks.cpp` `AbortContextTap` (installed at static init via `g_abort_tap_installed`)
  also handles SIGABRT and writes `nullcall_ctx.txt` (`lr`, `last_indirect_target`, r3, r4, r29-r31 of the dying
  guest thread) then `_exit(3)`. `crash_report.cpp` calls `std::signal(SIGABRT, OnAbort)` later, in
  `OnPreLaunchModule`, and discards the previous handler (no chaining). `std::signal` replaces the handler, so
  when `crash_report.cpp` is compiled and `NHL_CRASH_REPORT` is not `0`, `OnAbort` is the active SIGABRT handler
  and `nullcall_ctx.txt` is not written (inferred from the call order: static initializers run before launch);
  `AbortContextTap` is then only active in builds without `crash_report.cpp` or with `NHL_CRASH_REPORT=0`.
### hang_watchdog (`shared/diagnostics/hang_watchdog.cpp`)

- Why: a freeze (the picture stops, the relay drops the player after 10 s, the window has to be killed) left no
  crash file and a log that only said when frames stopped (2026-12-13, a player on a Mac through Wine).
- Started by `nhl::hang::Start()` right after `nhl::crash::Install` in `OnPreLaunchModule`. `NHL_HANG_WATCHDOG=0`
  turns it off. A thread named "Hang watchdog" reads `nhl::graphics::VkSwapCount()` (one per guest frame) every
  250 ms. Once frames have been coming, `NHL_HANG_SECONDS` (default 10, at least 3) without a new one is a freeze:
  one report per freeze, at most 3 a session, and `[hang] game frames again after N s` in the log if it recovers.
- The report: every other thread of the process (Toolhelp snapshot), its CPU time over one second (0 ms = blocked,
  about 1000 ms = spinning) and its call stack. A thread is suspended only to read its registers and memcpy up to
  128 KiB of its stack (bounds from its TEB); it is unwound from the copy after it resumes (`RtlVirtualUnwind`
  inside `__try`, stack and frame pointers moved into the copy), so a paused thread holding the heap, loader or log
  lock cannot hang the watchdog. Frames are named by `nhl::crash::FormatWhere` (`exe+0x... sub_XXXXXXXX+0x...`).
- Output: `logs/crash_<UTC>_hang.txt` ("RinkSide freeze report", version, online, the stall, then the threads) and
  `[hang]` warnings in the log (one line per thread, top 6 frames). The `crash_` prefix makes the launcher upload
  it with the end of the session's log; it shows "The game froze - a report was sent to the developers" for `_hang`
  files.
- Test: `NHL_HANG_TEST=<seconds>` makes the guest render thread sleep 20 s inside the indicator update
  (`sub_83665BC0`, `online/client/profile/name_tag_hooks.cpp`) that long after its first call. Rig:
  `tools/e2e/hang_report_test.ps1` (offline Play Now; passes when the report names `sub_83665BC0` and the log
  shows the report and the recovery; the report is copied to `out\bench\hang-test\`).
- `NHL_CRASH_STACK=1` (`shared/diagnostics/dev_watch.cpp`) is separate: it logs every new access-violation call chain to
  `crash_stack.txt`, including handled ones.

## shared/diagnostics/thread_probe.cpp

Purpose: find the gameplay simulation thread and how it paces itself, which lockstep netplay has to lock to the
frame (`online/client/netplay/netplay.cpp`). Enabled by `NHL_THREAD_PROBE=1` (any value except empty/`0`). The hooks are always
installed and are pass-throughs to the SDK entry when off (no timeout read, no shared write, no string built), except that the three wait hooks always call
`nhl::menu_probe::OnWaitReturned()` after the SDK call (a cheap load and branch when the menu probe is off).

Key symbols:
- `REX_HOOK_RAW(__imp__KeDelayExecutionThread)`, `__imp__KeWaitForSingleObject`, `__imp__NtWaitForSingleObjectEx`,
  `__imp__KeWaitForMultipleObjects`, `__imp__NtYieldExecution`, `__imp__NtSetTimerEx`: read the NT timeout
  (`ReadTimeout`, 100 ns units, negative = relative), `Record()` it, then call the SDK entry through
  `rex::ppc::HostToGuestFunction<&kx::..._entry>`. The `rex::kernel::xboxkrnl::*_entry` functions are
  declared at the top of the file.
- `Stat` per key `(guest thread id, thread start address, start context, return address `lr`, call name)`: calls,
  min/max timeout, count of infinite waits, `extra` (for `NtSetTimerEx`: `period_ms=N` and `apc_routine`), and the
  guest call chain at the first call (`GuestStack`: PPC back-chain, up to 14 frames: old r1 at `0(r1)`, caller LR at
  `-8(old r1)`).
- `nhl::ThreadProbeMark(ctx, what)`: tags the calling guest thread with a named event (no timeout). Called from
  `online/client/netplay/netplay_hooks.cpp` with `"VdSwap"` (hook `__imp__VdSwap`) and `"InputManagerUpdate"` (hook `sub_828972A8`).
- `nhl::ThreadProbeOnFrame()`: counter bumped from the `VdSwap` hook; every 300 presented frames it rewrites
  `thread_probe.txt`. Header line: `# after N frames: tid start context lr call calls min_ms max_ms infinite extra`,
  followed by `stack:` lines.

Simulation/UI: none of this changes behaviour. It observes all guest threads (sim, render, audio, loaders).
Gotchas: `thread_probe.txt` is rewritten in place (not appended); `GuestStack` uses `VirtualQuery` so unmapped
stack pages do not fault.

## online/client/diagnostics/score_probe.cpp

Purpose: find where the game keeps the final match score so the host can report it (see
[../online/client-online.md](../online/client-online.md) for the shipped reporting, `online/client/match/live_score.cpp`).
`NHL_SCORE_PROBE=1` runs only the cheap chain logger; `NHL_SCORE_PROBE=2` also runs the full memory scan.
`Level()` parses the integer, `Enabled()` is `Level() > 0`.

Key symbols and behaviour:
- `nhl::ScoreProbeOnFrame()`: called per presented frame from the `VdSwap` hook (`online/client/netplay/netplay_hooks.cpp`). The first
  call starts the threads (`std::call_once`): `ChainThread` always, `ProbeThread` when level >= 2. It counts frames
  (`g_frame`) and, when `g_shot_requested` is set (by `ProbeThread`'s 30 s report, so level 2 only), captures the presented image
  (`presenter->CaptureGuestOutput`) and writes `score_frame_<frame>.png` through `tools/replay/src/image_dump.h`
  `WritePng`.
- `ChainThread`: every 2 s writes `score_chains.txt`, one line `frame N:` with, for each of seven candidate
  pointer paths in `kChains[]` `{global, offset}` (`0x83B6DDD8+0x2C38`, `0x83B75184+0x2C38`, `0x83BDC7C4+0x2C38`,
  `0x83BC7290+0x1D88`, `0x83BC7294+0x39F8`, `0x83BD8338+0x2FC8`, `0x83BD8464+0x2E78`), the object read from the
  global and the two big-endian u32 values `obj+offset` and `obj+offset+4` (printed `global->pair:a/b`). A new
  session shows which path still lands on the live score. (Which of these is the real score is (unknown) here;
  the probe exists to find out.)
- `ProbeThread`: every 2 s snapshots committed readable 64 KiB pages in `0x40000000-0x70000000` and
  `0xA0000000-0xC0000000` (`ScanPages`) and tracks bytes that behave like a hockey score: step up by exactly 1,
  return only to 0, stay <= `kMaxScore` (30), fewer than 16 steps (more rejects the address). Every 30 s writes
  `score_candidates.txt` (`address value steps(frame...)`) and, for adjacent candidate pairs (low bytes 4 apart at
  address = 3 mod 4, "away at +0, home at +4"), `ptr_candidates.txt`: heap words pointing into 16 KiB before the
  pair, plus level 1 (`L1 [addr] = value`) and level 2 (`L2 [[addr] + off]`) pointers from the image data section
  (`0x82000000-0x84000000`).
- Memory: one 64 KiB snapshot plus one rejected bit per byte for each tracked page; snapshots of pages
  `ScanPages` no longer returns are dropped. Heap pages are copied under SEH (`CopyPage`), so a page the guest
  frees after `ScanPages` is skipped instead of crashing the game.
- Cost: a full scan every 2 s is slow; level 2 is for investigation only.

Simulation/UI: observer only (reads guest memory from background threads; no guest state written).

## shared/diagnostics/camera_probe.cpp

Purpose: dev aid for the "mirrored camera" bug (cameras framing the wrong end). `NHL_CAM_PROBE=1` logs which match
cameras run and which end they face. The file header and `shared/gameplay/camera_director_lock.cpp` explain the model:
camera director = `sub_8289F480()` (also `*(0x83B6DD00)`, constant `kDirector`); its end orientation is byte `+458`;
while the director updates its cut-in camera (slot `+588`) it sets `+461` and the getter `sub_83463040` returns `+459`
instead, which `sub_83468D50` sets at cut-in creation to `+458` or its inverse; `sub_834665C0` copies the getter into
camera state `+833` (`[0x83C9152C]`, constant `kCameraState`) every frame, and follow cameras mirror their target when
it is 1. The probe logs the setter, cut-in creations, `+833` changes and the `+833` readers that ran since the last
change. Once a second in play it logs the main camera's angle off the puck (`aim: ... off N deg`): about 60 for a
mirrored one. Game state byte `+424` of `AD` (`0x83C87508`) is the "ends swapped" state.

Hooked guest functions (this file owns these hooks; logging needs `g_on` = `NHL_CAM_PROBE`, but the `NHL_CAM_FORCE`
override on `sub_83463040` applies whether or not `NHL_CAM_PROBE` is set):

| Function | What it is (per code comments) | Probe action |
|---|---|---|
| `sub_83463060` | director end-orientation setter (r3 director, r4 value) | logs `set end orientation` with `+461` and `lr`, except from `lr 834669C4` (`sub_834665C0` puts its own reading back every frame) |
| `sub_83434428` | director vf84: recompute `+458` for a game situation (r4); `sub_834665C0` asks for situations 1 and 12 every frame | logs `situation N -> +458 ...` (change-suppressed via a key) except from `lr 83466964` / `83466994` |
| `sub_833FB6E8` | game state byte `+424` setter (read by vf84) | logs `AD+424 old -> new` |
| `sub_83463040` | the getter (vf+328) | `NHL_CAM_FORCE=0|1` forces `r3` to that value after the original runs (experiment; ignored when `NHL_ONLINE` is set and not `0`) |
| readers `sub_83414DF8`, `sub_834325B8`, `sub_83439B68`, `sub_83439DD8`, `sub_8343A4D0`, `sub_8343AB20`, `sub_8343AE18`, `sub_83444B40`, `sub_834457D0`, `sub_8345F298`, `sub_8345F800` | follow cameras and other readers of `+833` (header calls them "the +833 readers") | `READER(i, addr)` macro calls `Seen(i)` then the original; bit `i` goes in `g_seen` |
| shootout cameras `sub_834469B0`, `sub_83447300`, `sub_83447C50` (indices 11-13, labels `SO1/SO2/SO3`) | per-frame updates of Camera_GameplayShootout1/2/3 (from `shared/gameplay/shootout_camera.cpp` comments) | marked through `CamProbeSeenShootout(which)`, called by `shared/gameplay/shootout_camera.cpp` |

Exported helpers called by `shared/gameplay/camera_director_lock.cpp` (which hooks those functions itself): `CamProbeRefreshed(base)`
(after `sub_834665C0`; calls `Report`), `CamProbeCutIn(ctx, base)` (vf+0xC4 `sub_834677A0`), `CamProbeCutInOrientation(ctx, base)`
(cut-in setup `sub_83468D50`: r4 non-zero = keep, r5 = camera, r6 non-zero = flip `+458` into `+459`).

`Report(base)` logs one `[cam-probe] f<frame> dir +458 .. +459 .. +461 .. +8 .. +104 .. +440 .. | AD+424 .. | state +833 ..
+834 .. +835 .. | readers: ...` line when anything changed or every 600 frames.

Simulation/UI: the camera director is touched by both the render thread and the sim thread (cut-ins at goals,
shootouts, faceoffs), so camera hooks are lockstep-relevant. The probe itself only logs. `NHL_CAM_FORCE` changes the
director orientation getter, so the game ignores it online (`NHL_ONLINE` set).
Related fixes (not probes): `shared/gameplay/camera_director_lock.cpp` (`NHL_CAM_LOCK=0` disables), `shared/gameplay/shootout_camera.cpp`
(`NHL_SO_CAM_ORIG=1` keeps the game's value), `online/client/netplay/sim_camera_gate.cpp` (`NHL_DET_CAMGATE`). See
[simulation-and-netplay.md](simulation-and-netplay.md).

## shared/diagnostics/cpu_sampler.cpp

Purpose: built-in CPU sampler needing no admin rights or external profiler. Started from a static initializer
(`g_started`) in an anonymous namespace, so setting the env var is enough:

- Without a PDB (the opt build) guest functions are named from the recompiler's table; the body of a hooked function and host code show as `fn+<rva>`.
- `NHL_CPU_SAMPLE=<delay seconds>`: start sampling this long after launch (unset/empty = off).
- `NHL_CPU_SAMPLE_SECONDS=<n>`: sample window length in seconds (default 20, minimum 1).
- `NHL_CPU_SAMPLE_STACKS=<name;name>`: thread-name substrings (separated by `,` or `;`) to record call stacks for
  (default `GPU Commands`). Names come from `GetThreadDescription`.

How it works (`Run`): a background thread wakes about every millisecond (`Sleep(1)` with `timeBeginPeriod(1)`), lists
process threads once a second (`ListThreads`), suspends each (`SuspendThread`), reads `Rip` (`GetThreadContext`), and for
stack threads copies up to 64 KiB of raw stack (`kStackCopyBytes`), then resumes. Only plain memory copies run while a
thread is suspended (it may hold the heap or loader lock). After the window, stacks are unwound with DbgHelp
`StackWalk64` (`Unwind`, up to `kMaxFrames` = 32) reading from the copy (`ReadSampleMemory`), and addresses are symbolized
through the PDBs (`Symbolize`: `module!function`).

Output: `cpu_samples.txt` in the working directory. Per thread (threads under 1% busy are skipped, busiest first,
"busy" excludes `ntdll!Nt*`, `ntdll!Zw*`, `win32u!*` leaf functions): `== thread <tid> "<name>": busy N% of ticks`, the 40
hottest leaf functions, and for stack threads `inclusive (on the call stack)` (45) and `time in driver / Windows code, by the
game or SDK function that called it` (25; first frame in `nhllegacy!` or `rexruntime*`). Log lines `[cpu-sample] ...`.
Simulation/UI: pure observer. Resolving names needs the matching `nhllegacy.pdb`. Notes from using it:
`documentation/archive/perf-cpu-notes.md`.

## shared/diagnostics/dev_watch.cpp (and dev_watch.h)

Purpose: hardware write/read watchpoints on guest memory to find which recompiled function writes a value (for example
the skaters-on-ice counts), plus related samplers. Started by `nhl::dev::StartWatch(guest_base)` from
`OnPreLaunchModule` in `shared/app/nhllegacy_app.h` (`guest_base` = host address of guest address 0). Nothing runs unless one of
the env vars below is set.

Env vars and their syntax:
- `NHL_WATCH=<hexaddr>[:<bytes 1|2|4|8>][,<hexaddr>...]`: up to 4 watches (`g_watches` reserve 4; DR0-DR3). An item
  `*<hexpointer>+<hexoffset>` watches `[pointer] + offset` (heap objects), armed once the pointer is set and re-armed
  when it changes (the arming thread re-reads pointers every 20 ms).
- `NHL_WATCH_TEXT=<text>[|<text>...]`: texts of 4+ characters. `FindTexts` scans committed guest memory (`VirtualQuery` on the
  guest window) for the text as bytes and as UTF-16 big-endian (UTF-16 copies are watched first), logs where, and watches reads
  of the first character of copies found in the watch slots `NHL_WATCH` leaves free; each distinct call chain that reads
  it is logged once (`[watch-text] <addr> read by <chain>`, up to 400). Mirrors of an already-watched copy
  (`(guest & 0x1FFFFFFF)` equal) are skipped. `NHL_WATCH_TEXT_AFTER=<s>` delays the first search (default 5 s; search then repeats every 3 s).
  One field of a record found by its name (e.g. a player's rights byte):
  - `NHL_WATCH_TEXT_AT=<n>` (decimal, may be negative) watches the byte n bytes from the text instead of its first
    character, and takes only copies followed by a 0 byte (a padded name field);
  - `NHL_WATCH_TEXT_UPPER_AT=<n>` also needs a capital letter n bytes from the text (a player object's birthplace after
    his last name, where a database row has numbers);
  - `NHL_WATCH_TEXT_EVERY_MS=<ms>` searches again that often (default 3000; a search slows the game: 700 is about the
    least the menus still take presses at);
  - `NHL_WATCH_TEXT_NEW=1` leaves the copies of the first search alone and watches only later ones.
  Used for the Be a GM rights bug (documentation/game/bagm-32-teams.md): `NHL_WATCH_TEXT=Scanlin;NHL_WATCH_TEXT_AT=98;NHL_WATCH_TEXT_UPPER_AT=25`
  watches a player object's rights (+123; the last name is at +25). For a heap array of player objects, `NHL_WATCH=*<pointer>+<offset>:1`
  on the array pointer (the league's players: records at `0xBFB2EB60 + 8`, 556 bytes each, slot = player id) followed
  one player through a whole league set-up.
- `NHL_WATCH_READS_LATER=1`: keep the watch machinery running so probes can add addresses later via
  `nhl::dev::WatchReads(guest, len)`. (No caller of `WatchReads` exists in `offline/`, `online/client/` and `shared/` in this checkout; it is an API for
  ad-hoc probes.)
- `NHL_SAMPLE=<ms>`: every `<ms>` pause each thread running guest code and log its guest call chain when it differs from
  the last one (`[sample] t<tid>: sub_A <- sub_B ...`, up to 24 guest frames): where a screen that waits forever is waiting.
- `NHL_CRASH_STACK=1`: install `OnAccessViolation`; each access violation with a call chain not seen before (up to 5000) is
  appended to `crash_stack.txt` (time, thread id, read/write, fault address, symbol, chain, and exe offsets for
  `llvm-symbolizer --relative-address`). Handled violations (the emulator's own write traps on graphics memory) appear
  too; a crash is the last entry.

Mechanics: `Arm(tid)` sets each thread's debug registers (`Dr0`-`Dr3`, `Dr7` local enable, break on write, or read+write for
text watches). `OnException` (vectored handler for `EXCEPTION_SINGLE_STEP`) logs `[watch] <addr> <- <value> by <chain>`
only when the value changed (max 2000 lines). The call chain (`Chain`) is the host frames named `sub_XXXXXXXX` from
`nhllegacy.pdb` (`__imp__` stripped), via `StackWalk64`. DbgHelp is single-threaded, so every DbgHelp call in the game
(`SymbolOf`, `Chain`, `shared/diagnostics/cpu_sampler.cpp`, `NHL_AUDIO_PROF`, `shared/diagnostics/cp_prof.cpp`) holds `nhl::dev::DbgHelpMutex()` (recursive); nothing calls
`SymCleanup`. `NHL_WATCH_TEXT`'s memory search catches an access violation (a region freed after `VirtualQuery`) and
skips that region.
Public API (`dev_watch.h`): `StartWatch`, `WatchReads`, `GuestCallers(max)` (the calling thread's guest call chain as
`"sub_A <- sub_B"`; used by `online/client/network/xnet.cpp` and `online/client/gm-connected/gmc_trace.cpp` for tracing).
Gotchas: requires the PDB for names (`?` otherwise); a watchpoint on a hot address slows the game; the thread that does the
text search is never armed.

## shared/diagnostics/audio_probe.cpp

Purpose: probes for the "robotic gameplay audio" investigation (branch `fix/robotic-audio`, per the file header). Everything is
a pass-through hook on guest voice-engine functions unless its env var is set; stats are logged every 5 or 10 s with an
`[audio-...]` tag. The voice-engine and mixer hooks run on the game's audio/mixer threads (not the sim thread), so they cannot
desync a match. The exception is `sub_827F0F38` (the game's D3D Swap, per the comments here and in `shared/performance/frame_pacing.cpp`),
which this file hooks only to stamp frame boundaries for `NHL_MIX_STAMPS`; it is a pass-through otherwise, and because a guest
function takes one hook, any other hook on D3D Swap has to go through this one. The two
experiments (`NHL_AUDIO_CUBIC`, `NHL_AUDIO_SEGFIX`) change audio output only.

Mixer structure as documented in the code comments (guest functions):
- `sub_830A93D8`: the mixer frame; hands work to the mixer thread pool through `sub_830A7EE8(state, arg)`, which pops nodes
  `{job, next}` from the list at `state+616` and runs each job through its vtable (`+12` = job count/split, `+0` = run).
  Per-voice kernel (gain / pan / pitch) is one of those `+0` targets.
- `sub_830ABBF8` copies the interleaved frame into a planar 6 x 256 float buffer, post-processes with
  `sub_830AB9B0(state, buffer)`, then submits to the SDK. 48 kHz, 6 channels.
- Voice engine: `sub_825CB220` voice-chain orchestrator (engine r3, stages r4, chain r5); `sub_825CDE08` per-voice resampler
  wrapper; `sub_825DFFA8` live resampler driver (state r3, engine r4); `sub_825CAE60` linear resampler; `sub_825C3920`
  4-tap (cubic) resampler; `sub_825CA788` per-voice biquad filter; `sub_825C3300` gain stage; `sub_825CB958` constant-gain
  mix-accumulate; `sub_825CBAB0` ramped-gain mix-accumulate; `sub_825C1238` bus effect slot; `sub_825D1AB0` effect slot on
  one buffer; `sub_825B7470` XMA output reader converting big-endian int16 PCM to float; `sub_825DF710` channel
  routing/copy stage; `sub_825DC914`/`sub_825E5EB0` are call sites (`lr`) of the gain kernels. Engine fields used: `engine+30860`
  input buffer descriptor, `engine+30864` output descriptor (`+4` pointer, `+14` channel stride in floats), `engine+30880` new
  input / output sample count, `engine+64` work buffer. Voice state: `+68` 16.16 resample step, `+72` fraction, `+76`
  history offset (u16), `+78` max outputs (u16), `+80` history count (u8), `+81` taps, `+46` channel count.

Hooked functions and their env vars (one section of the file each):

| Env var | Hook(s) | What it does |
|---|---|---|
| `NHL_AUDIO_JOBS=1` | `sub_830A7EE8` (also calls `ProfRegister`), `NHL_AUDIO_PROBE_CALL` macro on `sub_830B0D70`, `sub_830AE7D0`, `sub_830B88E0` | every 5 s logs each distinct job vtable with `+0`/`+12` targets, distinct objects, child call targets (`kChildren` field/slot pairs from `sub_830CA748`/`sub_830CA988`/`sub_830CC8B8`), and call counts of candidate kernels (`[audio-jobs]`, `[audio-calls]`) |
| `NHL_MIX_DUMP=<file.wav>` | `sub_830AB9B0` (`DumpMix` in `shared/diagnostics/mix_dump.h`) | records the Metal or Vulkan 5.1 mix including referee announcements as submitted to the SDK: 48 kHz, 6-channel float WAV for the whole run (stops at the 4 GiB WAV limit, about 62 minutes, logging `[audio-mixdump] stopped`); header rewritten about every second so a killed run stays valid; logs `[audio-mixdump] start` to align with `[nhl-vk-fps]` lines |
| `NHL_MIX_STAMPS=<file>` (with `NHL_MIX_DUMP`) | `MixStamp` in `sub_830AB9B0` and `sub_827F0F38` (D3D Swap) | binary records `{u32 kind, u32 index, i64 ns}`: kind 0 = mix block written (256 samples), kind 1 = a rendered frame swap; maps frame boundaries onto the WAV sample clock |
| `NHL_FP_PROBE=1` | `FpProbe` in `sub_830AB9B0` and `sub_825CA788` | logs every change of the host MXCSR control bits (rounding, FTZ, DAZ) per thread plus the context's cached `fpscr.csr` (`[fp-probe]`) |
| `NHL_AUDIO_PROF=1` or `=all` | `sub_830A93D8`, `sub_830A7EE8` register threads (`ProfRegister`); `ProfThread` | sampling profiler (suspend/`GetThreadContext` every 500 us) of the mixer threads (`all` = every thread, keeping only guest `sub_8...` frames); every 10 s logs the hottest host functions (`[audio-prof]`) |
| `NHL_CP_PROF=1` | `NhlVkCommandProcessor::IssueDraw` registers the GPU command-processor thread (`nhl::dev::CpProfRegister`, `shared/diagnostics/cp_prof.cpp`) | sampling profiler of that thread every 250 us: copies the stack top while the thread is paused, resumes it, then unwinds the copy (unwinding a paused thread deadlocked the game); every 10 s logs the top functions by self and inclusive samples (`[cp-prof]`). Use the dev build so names resolve. 2026-12-03: the thread waits ~70% (WaitForPresenter, WAIT_REG_MEM) and draws ~20% |
| `NHL_AUDIO_GAIN=1` | `sub_825CB958` (`RecordGain`) | per (caller `lr`, dst) call count, gain changes and mean relative step, logged every 5 s (`[audio-gain]`) |
| `NHL_AUDIO_ZIPPER=1` | `sub_825CB958`, `sub_825CBAB0` (`RecordZip`) | checks gain continuity of bus sends: a block's starting gain vs the previous block's ending gain; step counts per caller every 5 s (`[audio-zip]`, raw samples `[audio-zipraw]` / `[audio-zipstep]` after 180-185 s) |
| `NHL_AUDIO_ARGS=1` | `NHL_AUDIO_ARGS_HOOK` macro on `sub_825C5CC0`, `sub_825C6818`, `sub_825D52A8` | first 6 calls' registers and call rate (`[audio-args]`) |
| `NHL_VOICE_DUMP=<dir>` | `VoiceDump` from `sub_825CAE60`/`sub_825C3920` (`rs_`/`rs2_`), `sub_825CA788` (`flt_`), `sub_825C3300` (`vol_`), `sub_825D1AB0` (`slotin_`/`slotout_`), `sub_825C1238` (`fxin_`/`fxout_`/`fxoutb_`), `sub_825CB958` (`bus_`), `sub_825DFFA8` (`voice_`) | per-voice/stage 48 kHz mono float WAVs in `<dir>`; `NHL_VOICE_DUMP_ONLY=<comma list of kinds>` filters (e.g. `bus`), `NHL_VOICE_DUMP_DELAY` seconds after process start before recording (default 165), `NHL_VOICE_DUMP_SECS` length (default 30). One file stays open per voice/stage; the first file that cannot be opened (CRT stream limit, 512) logs a `[voice-dump]` warning and later failing voices are not recorded. Note `online/client/social/voice.cpp` also reads `NHL_VOICE_DUMP` (a different feature: the voice-chat player's output WAV, see [../online/client-online.md](../online/client-online.md)) |
| `NHL_AUDIO_GAINLOG=<file>` (+ `NHL_AUDIO_GAINLOG_DELAY`, default 150 s) | `LogGainCall` from `sub_825C3300`, `sub_825CB958`, `sub_825CAE60`, `sub_825CA788`, `sub_825D1AB0`, `sub_825C1238`, `sub_825B7470` (+ `NHL_AUDIO_RAWLOG_HOOK` on `sub_825C95B0`, `sub_825D1898`) | raw binary log of every call for 20 s after the delay: 16 u32 (`lr`, r3-r8, r25-r31, host ms, function id) + 3 f32 (f1-f3) |
| `NHL_AUDIO_CUBIC=1` | `sub_825CAE60` | experiment: run the cubic resampler `sub_825C3920` wherever `sub_825CDE08` picked the linear one (logs `[audio] NHL_AUDIO_CUBIC`) |
| `NHL_AUDIO_SEGFIX=1` | `sub_825CA788` | experiment: when the voice chain filled a block in segments (resampler output < 256, count at `engine+30880`), run the biquad on the segment length instead of 256 (applies for callers `lr 825DF5EC` and `825DAE18`) |
| `NHL_AUDIO_SRCCHECK=1` | `sub_825CDE08`, `sub_825DFFA8`, `sub_825DFF00` | checks the resampler wrapper: stored history count / fraction vs recomputed, linear kernel output vs a reference interpolation; driver output-count distribution and history consistency (`[audio-src]`, `[audio-srcdrv]`, `[audio-srcshort]`, `[audio-kern]`) |
| `NHL_STAGE_PROBE=1` | `NHL_STAGE_HOOK` macro on `sub_825E8268`, `sub_825DC148`; also `sub_825DF710`, `sub_825DFFA8` | block-edge continuity (second difference at samples 0/1 vs block mean) of each voice-chain stage's input and output, plus output resolution (is value*32768 an integer, trailing zero bits) (`[audio-stage]`, `[audio-res]`) |
| `NHL_COPY_CHECK=1` | `sub_825DF710` | compares routing stage output with input for shifts of -4..4 samples (`[audio-copy]`) |
| `NHL_HISTORY_CHECK=1` | `sub_825DFFA8` (`HistBefore`/`HistAfter`) | checks nobody changed a voice's carried-over resampler history between blocks (`[audio-hist]`) |
| `NHL_PITCH_PROBE=1` | `sub_825DFFA8` (`PitchProbe`) | how often the resample step changes per voice and by how much (`[audio-pitch]`) |
| `NHL_CONVERT_CHECK=1` | `sub_825B7470` | for mono reads, compares every converted float with its source sample, by source/destination alignment; also checks whether each ring read is contiguous with the last (`[audio-conv]`, `[audio-cont]`) |
| `NHL_CHAIN_PROBE=1` | `sub_825CB220` | logs each distinct stage-function sequence of the voice chain with counts every 10 s (`[audio-chain]`) |

Env vars `NHL_AUDIO_ARGS_HOOK`, `NHL_AUDIO_PROBE_CALL`, `NHL_AUDIO_RAWLOG_HOOK`, `NHL_STAGE_HOOK` are C macros in this file, not
environment variables. Host audio queue depth is separate: `NHL_AUDIO_MAXQFRAMES` (`shared/app/nhllegacy_app.h`, default 16).

## Crash handling, frontend callbacks and movie probes

`shared/diagnostics/diag_hooks.cpp` handles crashes and sampling. `shared/frontend/apt_trace.cpp` dispatches menu events. `shared/media/vp6_hooks.cpp` owns the movie hooks and probes.

Always on:
- `AbortContextTap` (SIGABRT, installed at static init): see Logs / crash section (`nullcall_ctx.txt`; replaced by `crash_report.cpp`'s handler when that is installed).
- `sub_8306B6A0` (generic thread-create wrapper): pass-through that stores the guest base into `g_guest_base` for the
  guarded-read helpers (`SafeGuestLoadU32`, which `VirtualQuery`s before loading).
- `sub_833FBEA0` (`REX_HOOK_RAW`): the shared empty stub that the front end's ActionScript `Trace` opcode
  (`sub_82486E28`, slot `0x26` of the interpreter table at `0x83B4B028`) prints through (callback at `0x83D95448+24`, format
  `AptTrace: %s`; retail points it at this stub, as it does the table's unimplemented opcodes, so only calls with `r3 ==
  0x8232FA64` are traces). Every build forwards the text (`r4`) to `nhl::online::OnAptTrace` (`online/client/lobby/lobby_positions.cpp`,
  the players' lineup picks); with `NHL_APT_TRACE=1` it also logs `[apt] <text>` (non-printable bytes as `.`, max 400).
  UI only (front end).

Compile-time-gated (flip `static constexpr bool` and rebuild; all are `false`):
- `g_teamcolor_probe`: hook of `sub_829BCC18` (the only code referencing the `HOME_TEAM_COLOUR` / `AWAY_TEAM_COLOUR` /
  `TEAM_COLOUR` material parameter strings; binder for the recolor shader `player_equipment_recolor_cz.fxo`) dumps r3-r6 and the
  material object as hex and floats to `teamcolor_probe.txt` (first 32 calls). Comment: "binder never fires in-game (dead end)".
- `g_vp6_probe`: `sub_8276AC70` (VP6 per-block driver, virtual dispatch through the singleton at `*(0x83B3AA10)`) logs the vtable
  chain to `vp6_probe.txt` (comment notes an earlier draft said `0x83B7AA10`; re-verify by disassembly before reviving).
  Chain mapped 2026-07-06: `documentation/archive/vp6-fork-investigation.md`.
- `g_vp6_harness`: differential-harness reconnaissance: `sub_8276AC70` pre/post dumps (`vp6_harness.txt`),
  `NHL_VP6_SWEEP_HOOK(addr)` macro hooks on `sub_82670768`, `sub_82671568`, `sub_8276ADB0`, `sub_8277C350`, `sub_8277A248`,
  `sub_82779550`, `sub_82778BE8`, `sub_82776BD8`, `sub_82776AE0` (frame driver `sub_8277ABB8` callees plus a sibling of the block
  driver; pre/post dump to `vp6_sweep.txt`), and `sub_8277ABB8` object/plane dumps to `vp6_frame.txt`.
- `g_stacks_on`: guest call-stack sampler (`DumpGuestStacksOnce`): two snapshots 10 s apart at t=30 s and 40 s of every guest
  thread's back-chain to `guest_stacks.txt` (annotate with `tools/re/annotate_guest_stacks.py`). A sample is `documentation/re/evidence/guest_stacks.txt`.
- `g_ft_on`: single-frame GPU trace dumper (`gs->RequestFrameTrace()` every 1.2 s, 40 times, starting 2 s in, per the
  code; the comment above it still says "every 3s for ~4 min starting 45s in", which is stale); needs
  `trace_gpu_prefix` set in `nhllegacy_app.h` (it is: `gpu_trace/`).
- `g_palette_dump`: scans physical `0x1d000000-0x1d400000` for the packed team-colour palette (tint-black equipment bug) at 90/130/170 s
  into `palette_dump.txt`.

Env-gated VP6 codec RE (no rebuild; files append to the working directory; `shared/media/vp6_bridge.cpp` is the host-decode
bridge, documented in [frontend-and-assets.md](frontend-and-assets.md)):
- `NHL_VP6_IDCT=1`: hooks `sub_827D2FE8` and `sub_82898660` (the two scalar VP3-family IDCTs, identified by constants
  46341/54491/60547/64277/36410; contract r3 -> int16[64] transformed in place). Writes call counts every 1024 calls to
  `vp6_idct_calls.txt` and pre/post blocks for up to 64 HIGH-AC blocks (>= 6 nonzero AC or |AC| >= 300) to `vp6_idct_io.txt`.
  Per comments they do not run during the EA-logo movie.
- `NHL_VP6_RECON=1`: `sub_827C2848` (vectorized VMX128 float-IDCT per-block reconstruction; stores pixels with `vpkshus128`):
  dumps r3-r10 and 160 B around each pointer-like register pre/post for up to 48 calls gated to blocks with real AC energy
  -> `vp6_recon_io.txt`.
- `NHL_VP6_PUB=1`: `sub_83067DF8`, `sub_83067EA8`, `sub_83067F58` (guest optimized memcpy variants; r3 dst, r4 src, r5 len): logs
  movie-sized row copies (len 0x500 luma / 0x280 chroma, first 96) with `lr` -> `vp6_pub.txt`; finds the publish seam.
- `NHL_VP6_PUB2=1` / `NHL_VP6_TESTPAT=1` / `NHL_VP6_BRIDGE` (default on, `=0` opts out): hook of `sub_8277CC98` (the movie
  player's plane publish; r6 width, r7 height, r9 output descriptor with Y/U/V plane pointers at +16/+20/+24, dims at +64/+68). `PUB2`
  logs args and the descriptor to `vp6_pub2.txt` (first 40); `TESTPAT` overwrites the published planes with a gradient (proves
  the injection seam); the bridge calls `Vp6BridgePublish(...)` to overwrite planes with the next ffmpeg-decoded frame. With all three off the hook
  is a plain call-through.
- `NHL_VP6_CHUNK=1`: `sub_8277ABB8` (frame driver; called once per movie, decode is async) counts calls and dumps the r4 chunk
  descriptor (256 B) for 12 calls -> `vp6_chunk.txt`. `sub_8277ABB8` also calls `Vp6BridgeOnMovieSetup()` unconditionally.
- `NHL_VP6_RGBA=<hex physical addr>` (address from the SDK-side `NHL_VP6_TAP` log): after each frame-driver call dumps the
  1280x720 RGBA movie frame to `vp6_rgba_NNN.raw` (about 3.7 MB each; first 12); a sampler thread (25 s delay, 100 ms polls,
  checksum dedupe, up to 16 distinct frames) also dumps during playback.
- `NHL_VP6_TRAP=<hex phys addr>`: plane write-origin trap: after 20 s, protects one 4 KiB page (+0x40000 into the plane) under
  every host alias (physical view and raw `0x80/0xA0/0xC0/0xE0` windows), catches the first write in a vectored handler
  (`Vp6TrapHandler`), logs host RIP (exe-relative), `lr`, r3-r5 to `vp6_trap.txt`, and re-arms every 25 ms (up to 200 hits). Trap
  runs may show extra visual glitches (it bypasses the runtime's write watch).
- `NHL_VP6_SWEEP_HOOK` is a macro name, not an env var.

Gotchas: all VP6 hooks apply to the boot/intro movie decode (UI/boot only, never the sim). `NHL_VP6_BRIDGE` defaults ON, so
`sub_8277CC98` always runs the pass-through plus the bridge unless `NHL_VP6_BRIDGE=0`. `NHL_VP6_IDCT`, `NHL_VP6_RECON`,
`NHL_VP6_PUB`, `NHL_VP6_PUB2`, `NHL_VP6_TESTPAT` and `NHL_VP6_CHUNK` are tested with `std::getenv(...) != nullptr`, so any value,
including `0` or empty, turns them on; unset them to turn them off.

## shared/frontend/favorite_team_probe.cpp

Despite the name this is a behaviour hook file plus trace: the "native bridge" for the favourite-team TV tile and the
favourite-team picker (docs: `documentation/game/favorite-team-tile.md`, `documentation/game/modern-favorite-teams.md`; schedule data in
`shared/frontend/favorite_schedule.cpp`, modern team data in `shared/frontend/modern_teams.h`). Only the logging is diagnostic:
`NHL_FAVORITE_TILE_TRACE=1` enables `[favorite-tile]` lines, capped at 256 events (`Record()`); the hooks themselves always
run (the tile feature is in this build). UI/front end only, never the sim.

Hooked guest functions (all `REX_HOOK_RAW`):

| Function | What it is (per comments) | What the hook does |
|---|---|---|
| `sub_82ACF1A8` | ION_GameSetup registration -> `sub_832EFDD0` -> provider vtable +0x28 (the tile's attribute provider; r4 = output) | runs the original, then if `nhl::schedule::Current(favorite)` has a game, sets TYPE (0 = regular-season matchup), home and away team ids and DATE on the output through `sub_826EB0E8` (set integer attribute) and `sub_826EB1D8` (set string attribute) with a temporary guest string frame (`rex::CallFrame`); skipped while a modern team's art is not ready. Logs `[favorite-schedule] applied ...` |
| `sub_829F9E18` | native profile byte-valued setting getter; slot 28 = favourite team (proven by Anaheim=0, Toronto=27) | after the original, `nhl::schedule::Request(selected)` (uses `ExtraFavorite()` if set) and records `provider_favorite` |
| `sub_82BAC198` | legacy schedule lookup (r3 favourite id, r4 44-byte output) | trace only (`[favorite-tile] legacy ...`) |
| `sub_826EB0E8` / `sub_826EB1D8` | attribute set integer / string | trace only (`integer K=V`, `string K='V'`) |
| `sub_82BDB1B0` | frontend attribute provider; verified live ASSET_ID setter caller, `lr=82BDB5CC` | for any modern team id (`nhl::modern::Find(r4)`), runs the original with team 0 instead (except id 22); when that team's art is ready it then writes ASSET_ID, full/short name, abbreviation, colour and secondary colour through `sub_826EB0E8` / `sub_826EB1D8` |
| `sub_82BD0FE0` | ION_Team.GetIDs list builder (r4 league, r5 filter, r8 list holder); picker filter is FILTER_FRANCHISE (14), SORT_NONE (0), NHL league (0); found only in the favourite picker by a scan of all 579 frontend BIGs | when the filter matches and exactly 30 entries were added, appends Seattle and Vegas (ids 30, 31) through `sub_826EBA18`; logs `[modern-team] added Seattle and Vegas to favorite picker (32 entries)`. With the 32-team roster (native 30 in the list) appends the clubs the 30-entry list left out; logs `[modern-team] favorite picker: the roster's 30 clubs and the 2 its list left out`. For league 16 (the PWHL's) the list is replaced by its 12 teams (`sub_826EB708` then `sub_826EBA18`); logs `[pwhl] the PWHL's league lists its 12 teams` once |
| `sub_82A70D30` | league attribute provider (r4 league, r5 attributes) | for league 16 sets ASSET_ID 16 and NAME `PWHL` after the original (the game's are the CHL's) |
| `sub_826EBA18` | list add | tracks the entry count while a picker list is being built |
| `sub_826F1948` | ION_Profile.GetFavouriteTeamID | in the picker's immediate read after the unique list, returns the frontend-only virtual id (via `sub_82478EB8`); everywhere else (Play Now, practice, rosters, HUT) returns the real team |
| `sub_82A7E588` | resolved favourite setter (also picks Play Now defaults) | translates the Seattle/Vegas ids to extra favourite 30/31 and passes `r4 = 0` (the native-safe value) to the original; `SetExtraFavorite` when called from `lr 826F19C8`; always `nhl::schedule::Request(...)` and logs `[modern-team] favorite selected=...` |

Helpers: `FrontendId(index)` maps 30/31 to `nhl::modern::kSeattle` / `kVegas`; `Text(base, addr, limit)` reads bounded guest strings
for traces. `nhl::schedule::` and `nhl::modern::` live in `shared/frontend/favorite_schedule.*` and `shared/frontend/modern_teams.h`.
`NHL_SCHEDULE_OFFLINE=1` (in `shared/frontend/favorite_schedule.cpp`, `Fetch`) skips the network schedule fetch (WinHTTP to the NHL web API host).

## shared/gameplay/tunable_registry_dump.h

Header-only enumerator of the engine's tweak registry (`gXxx` tunables: physics, skating, collision, animation, AI, fighting, goalie,
rules), used by two startup modes in `NhllegacyApp::LaunchModule` (`shared/app/nhllegacy_app.h`) and, via the same enumeration
code, by the overlay's live tunable store (`shared/gameplay/tunable_runtime.h` `TunableRuntimeStore`, `shared/renderer/core/nhl_tunable_store.h`,
persisted to `nhl_tunables.json`; plan in `documentation/archive/engine-settings-editor-plan.md`; shipped data `tools/tunables/data/tunables_schema.json`,
`tools/tunables/data/tunable_values_runtime.json`). Port of `nhl-database-studio/crates/tdb-eboot/src/tuning_pool.rs` (external repo) to run on the
decompressed image in guest memory.

Pool record grammar (from the file header): `record ::= [category]? name [default|label]? terminator`; `category` = ASCII containing
`/` (e.g. `AI/Shooting/Desperation`); `name` matches `g[A-Z]\w*`; `default` = one 4-byte big-endian float or i32 (sparse); `label` =
human text; terminator = 4 zero bytes at a 4-byte boundary; strings NUL-terminated and 4-byte aligned; category propagates statefully.

Key symbols (namespace `nhllegacy`):
- `EnumerateTunables(img, base_va, img_size)` -> `std::vector<TunableRec>` (category, name, label, `has_default`, `default_bits`, `name_va`,
  `default_va`): walks the mapped image word by word and accepts a run only with >= 8 named records (`kMinNamesPerRun`) and at least one
  category (rejects scattered code strings; isolates the main pool and the separate HUT pool). Tolerances `kMaxGapWords` 8,
  `kMaxZeroWords` 16, `kMaxStr` 512.
- `DumpTunableRegistry(img, base_va, size, txt_path, json_path)`: static dump: top-level category histogram plus full catalog (text) and a
  JSON array with `category`, `name`, `label`, `group`, `type`, `name_va`, optional `default_bits`, `default_va`, `default_f32`.
- `DumpTunableValuesRuntime(vbase, txt, json, catalog_path)`: runtime pass after the guest registered its tweaks: one page-safe walk of
  the game image only (about 30 MB, `VirtualQuery` per region, each region scanned under SEH) looking for big-endian pointers to each name string.
  A matched word is the name slot of a tweak object (`tr_decode_tweak`): the object starts 8 bytes before it, with the vtable at +0 and the
  type code at +0x10 (1 = bool, 2 = int, 4 = float; other codes are skipped). A bool's live value is the byte at +0x1D, an int's or
  float's the word at +0x28. Records `value_bits`, `value_f32`, `value_i32`, `value_va` (patch site), `record_va`, and `scalar` (decodes to a
  plausible non-pointer scalar). Writes the text, a JSON and the merged schema `tunables_catalog.json` the editors consume (name, `name_va`,
  `category`, `category_ok`, `group`, `label`, `type`, `located`, live fields).
- Helpers: `tr_infer_type(name, have_value, bits)` guesses `float`/`int`/`bool` from the name (bool prefixes `gIs`, `gHas`, `gEnable`, `gUse`,
  `gAllow`, ...; int words `Num`, `Count`, `Frames`, `Ticks`, `Index`, `Iterations`, `Steps`) and value bits (a hint, not authoritative);
  `tr_category_ok` / `tr_pathlike_category` reject asset paths misattributed as categories; `tr_group(category, name)` = category if valid else the
  first two camelCase tokens of the name; `tr_plausible_float`; `tr_json_escape`.
- Includes `overall_weights_dump.h` for `be_u32`, `be_f32`, `rt_readable`.

Startup modes in `shared/app/nhllegacy_app.h` (`LaunchModule`), all write next to the exe (`rex::filesystem::GetExecutableFolder()`):

| Env var | Mode | Output |
|---|---|---|
| `NHL_DUMP_TUNABLES=1` | static: enumerate the pool from the mapped image (`kImageBase 0x82000000`, `kImageSize 0x1EA0000`) and fast-exit without launching the guest | `tunable_registry.txt`, `tunable_registry.json` |
| `NHL_DUMP_TUNABLES_RUNTIME=1` | boot the guest, wait `NHL_DUMP_DELAY_MS` (default 12000 ms) for tweak registration, scan, then `TerminateProcess` | `tunable_values_runtime.txt`, `tunable_values_runtime.json`, `tunables_catalog.json` |
| `NHL_DUMP_OVERALL_WEIGHTS=1` | static scan for `gCardOverallWeights_{Forwards,Defense,Goalie}` (category `HUT/CardOverall`) and weight arrays (`shared/diagnostics/overall_weights_dump.h`), fast exit | `overall_weights_dump.txt` |
| `NHL_DUMP_OVERALL_RUNTIME=1` | runtime variant of the above (same delay) | `overall_weights_runtime.txt` |
| `NHL_DUMP_IMAGE=1` | write the decompressed guest image (`0x82000000`, `0x1EA0000` bytes) and fast-exit, so static tables can be located offline (the xex is LZX-compressed) | `guest_image_dump.bin` |
| `NHL_ANIM_DECODE=<out>` | headless animation decode harness (`shared/media/anim_decode.cpp`); `1` = log-only, other = report path; `scan*` boots the guest and scans for resident animation (`anim.cba`) records after the data loads (wait up to `NHL_DUMP_DELAY_MS`, default 300000) | `anim_scan_report.txt` |

Also: the overlay's Developer tools button runs `nhllegacy::ScanStickList` (`shared/diagnostics/stick_list_scan.h`) to find the create-player stick picker list in
live guest memory (writes `stick_list_scan.txt`; one scan at a time, a click during a scan is ignored; a region freed
mid-scan is skipped under SEH; it costs several passes over all committed guest memory, so not during a live match), and `NHL_TRACE_STICK_OPEN` / `NHL_TRACE_TEXLIB_OPEN`
(in `shared/filesystem/loose_tree_device.cpp`) capture host stacks as RVAs via `nhllegacy::CaptureStickCaller` (`shared/diagnostics/stick_caller_trace.h`) to
`stick_caller_trace.txt` / `texlib_caller_trace.txt`.

## shared/diagnostics/menu_probe.cpp (menu latency probe)

`NHL_MENU_PROBE=1` (file `menu_probe.txt`) or `=<file>`. Lines: `<QPC us> <host tid> <event>`. Events: `press`/`release <bit>`
and `mark<text>` (from `shared/diagnostics/dev_pad.cpp`), `poll <buttons>` (`PadSampled`, from `shared/diagnostics/dev_pad.cpp` and `shared/input/input_block.cpp`),
`tick` (a 60 Hz main loop frame per the menu_probe header; logged from the `online/client/netplay/det_clock.cpp` hook of `sub_828A0360`, which that
file calls the skip check at the top of every sim tick), `fe <us>` (hook of `sub_8299B4A8`, the front-end update
that runs the ION 30 Hz pump and advances Apt movies), `ion <us>` (hook of `sub_826FBD68`: one ION script runtime step, called by the FE pump
through `0x83D945B4` vfn +8 once per 33,333 us), `open <since_wait_us> <path>` / `close <path>` (from `shared/filesystem/loose_tree_device.cpp`), `swap <n> <draws> ...` and
`present <n> <paints>` (`swap` from `shared/renderer/core/nhl_vk_backend.cpp`, `present` from `shared/renderer/core/nhl_overlay.cpp`). Buffered, flushed every 100 ms by its own thread. Consumers:
`tools/e2e/menu_bench.ps1`, `tools/analysis/menu_bench.py`. API (`shared/diagnostics/menu_probe.h`): `nhl::menu_probe::Log` (formats and calls `Write` only when `g_on`), `Write`, `PadSampled`, `OnWaitReturned`, `SinceWaitUs`; `g_on` is the one-load-and-branch gate.
UI/front end timing only.

## Related dev tooling (summary, details in other docs)

- `shared/diagnostics/dev_pad.cpp`, `NHL_DEV_PAD=<command file>`: scripted pad 0 for unattended runs. A host thread polls the file every 50 ms: it renames
  it to `<file>.taken`, opens that without sharing (so it waits for a writer that still has it open), deletes it on close and runs the
  commands in order. Appends after the rename land in a new `<file>`; drivers append and create the file as before. Commands (one per line): button names `A B X Y START BACK GUIDE UP DOWN LEFT RIGHT LB RB LS RS [ms]` (tap,
  120 ms default), `LT|RT [ms]`, `LX|LY|RX|RY <v> [ms]` (-32768..32767, 500 ms default), `wait <ms>`, `tick <n> [button [ticks]]` (waits for the match's A tick
  n; needs `NHL_DEV_BENCHSEED`), `shot <name>` (PNG beside the command file), `mark <text>`, `say <text>` (chat line), `accept|decline` (game invite), `stick chase|off` (in live play, play by itself as a clumsy player), `real on|off` (merge the real controller in from then on, as `NHL_DEV_PAD_REAL=1` from the start; only the copy in front with `NHL_INPUT_FOCUS=1`: hand a person a shootout the script cannot finish). With it set the real pad is
  ignored unless `NHL_DEV_PAD_REAL=1`; `NHL_INPUT_FOCUS=1` limits the real pad to the focused window's copy. Unset = pass through.
- `shared/diagnostics/dev_bench_seed.cpp`, `NHL_DEV_BENCHSEED=<u32>`: re-seeds the main RNG at every A tick (called from the probe hook in `online/client/diagnostics/probe.cpp`) and sets the gameplay seed at the first so CPU
  benchmarks replay the same match. `NHL_DET_RNGSEED` pins the boot seed (`online/client/netplay/netplay_hooks.cpp`, hook of `sub_82775F68`).
- `shared/app/fast_boot.cpp`, `NHL_FAST_BOOT=<speed>` (> 1): scales the guest clock until the main menu background asset opens (`nhlmainmenubackground.big`).
- `shared/performance/cpu_affinity.cpp`: `NHL_PIN_PCORES=0` disables P-core pinning on Intel hybrid CPUs; `NHL_TIMER_RESOLUTION=0` skips the timer-resolution request.
- Test rigs and which scripts use which env vars: [../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md).
- Netplay hash/dump envs (`NHL_NETPLAY_*`): [simulation-and-netplay.md](simulation-and-netplay.md). Online/observer probes (`NHL_PROBE`, `NHL_C1_*`, `NHL_GMC_TRACE`, ...): [../online/client-online.md](../online/client-online.md),
  [../online/spectating.md](../online/spectating.md), [../online/gm-connected.md](../online/gm-connected.md). Hooking method: [../re/hooking-guide.md](../re/hooking-guide.md).

## Output files written by the probes

| File | Written by |
|---|---|
| `thread_probe.txt` | `NHL_THREAD_PROBE` (rewritten every 300 frames) |
| `score_chains.txt`, `score_candidates.txt`, `ptr_candidates.txt`, `score_frame_NNNNNN.png` | `NHL_SCORE_PROBE` |
| `cpu_samples.txt` | `NHL_CPU_SAMPLE` |
| `crash_stack.txt` | `NHL_CRASH_STACK=1` |
| `logs/crash_<UTC>.txt` | `shared/diagnostics/crash_report.cpp` |
| `nullcall_ctx.txt` | `AbortContextTap` in `shared/diagnostics/diag_hooks.cpp` |
| `vp6_*.txt`, `vp6_rgba_NNN.raw`, `teamcolor_probe.txt`, `palette_dump.txt`, `guest_stacks.txt` | `shared/media/vp6_hooks.cpp` (see its section) |
| `menu_probe.txt` | `NHL_MENU_PROBE` |
| `tunable_registry.*`, `tunable_values_runtime.*`, `tunables_catalog.json`, `overall_weights_*.txt`, `guest_image_dump.bin`, `anim_scan_report.txt` | startup dump modes (`NHL_DUMP_*`, `NHL_ANIM_DECODE`) |
| `NHL_MIX_DUMP` / `NHL_MIX_STAMPS` / `NHL_VOICE_DUMP` / `NHL_AUDIO_GAINLOG` paths | `shared/diagnostics/audio_probe.cpp` |
| `replay_frame.png`, `live_frame.png`, `gpu_trace/...` | renderer capture and replay modes ([env-vars.md](env-vars.md), [../renderer.md](../renderer.md)) |

`NHL_PROBE_INPUT_TRACE=1` with `NHL_PROBE=1` logs `[probe-input]` for the
first 32 live A ticks per match: AD+0xA8 game time, local record index, main-RNG
state hash and the current 0xFC-byte OCUQ record in hex. It is read-only and
bounded; off by default. Use it to distinguish differing consumed inputs from
state drift when opening archives and placement already agree. Raw bytes include
record header/counts as well as flags/pads, so compare their layout before treating
a byte difference as gameplay input divergence.

With `NHL_PROBE=1`, `[probe] live play started at index ... game time ...` marks
actual GAME_ON with physics active, rather than the earlier faceoff entry.
The E2E rigs use this to avoid empty gameplay coverage on slow-rendering clients.
