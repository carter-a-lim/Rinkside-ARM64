# Apple Silicon engine changes and verification

The [baseline](index.md) covers upstream commit `7beb5939`. The repaired build
uses [a combined engine list](../../../tools/build/engine.cmake) with separate
platform services. The baseline CSV files deliberately describe the old build.

## Build evidence

- The default production Windows source inventory still has 203 distinct
  repository paths. The comparison excluded optional log2 and import tracing.
  Both production targets select all 137 paths from the combined list. Mac
  CMake rejects unclassified C++ files in the checked engine directories.
  The inventory does not check preprocessor branches or linking on Windows.
- Built the native Apple Silicon client in Release mode. Compiled the client
  objects locally and reused existing translated guest objects and Metal SDK
  libraries. Generated the guard and PWHL functions against the Metal guest
  source. The executable linked with the real observer, late-join and score
  implementations. No substitute gameplay implementations were used.
- The standalone Rust launcher and builder compiled in release mode. The
  three Rust suites passed 38 tests. The Swift helper type-checked, the
  publication guard rehearsal passed and the bundled apps passed deep
  signature and arm64 checks.

## Repeating the checks

Use the [Mac build instructions](../../macos.md) with the matching game
installation and patched SDK. For a packaged launcher, point `app` at
`Contents/Helpers/RinkSide.app` inside it. The tests create isolated profiles.

```sh
app=out/macos/RinkSide.app
python3 tools/e2e/macos_smoke.py --app "$app" --game out/game
python3 tools/e2e/macos_social.py --app "$app" --game out/game
python3 tools/e2e/macos_performance.py "$app" out/game
python3 tools/e2e/macos_graphics.py --app "$app" --game out/game
python3 tools/e2e/macos_netplay.py --app "$app" --game out/game --live-ticks 180
bash tools/e2e/macos_release_guards.sh
```

| Scenario | Local observation |
| --- | --- |
| Startup and input | Six distinct 720p captures and a saved language. Controller chat opened, sent, received and closed. F1 and View + RB changed all seven effects. Settings persisted and reset. |
| Graphics | Windowed and fullscreen fit averaged 90.0 and 90.1 FPS at 90. Bilinear and borderless MetalFX averaged 60.0 and 60.1 at 60. A 2× fullscreen shutdown timed out once. The separate retry passed at 27.7 FPS with a 30 cap. |
| Direct Play | Both local clients applied P1 and P2 input on the same frames and matched 180 live simulation ticks. Host confirmations for ticks 1 and 121 were 3.967 seconds apart after pacing the swaps. Before pacing the virtual 30 Hz clock could advance at 60 swaps per second. |
| Offline Play Now | Windowed 1280×720, 60 FPS cap, display sync off, system scaling. The bundled game reached puck drop and averaged 60.0 FPS over 492 live frames using the existing library with an isolated profile. |

## Launcher verification

The staged launcher and the previously installed game each ran a local
Colorado–Vegas game using disposable profiles and the same linked library.
Both displayed about six seconds of game clock per second in the opening
stretch. With `NHL_TEST_EVENTS=1:log,61:log,121:log,181:log,241:log`, the
new client recorded 240 live simulation steps in 7.996 seconds. The two
processes averaged 57.3 and 59.4 rendered frames per second respectively
while running together. Both exited normally.

For audio, the staged game used a disposable profile with `voice=1`,
`NHL_VOICE_LOOPBACK=1`, `NHL_VOICE_TONE=440`, `NHL_VOICE_STATS=1` and
`NHL_VOICE_SILENT=1`. The last sample logged 6,016 sent, 6,016 received
and zero concealed frames. The optional WAV dump had nonzero signal.
This exercises the shared codec and SDL output without opening a microphone.

## Follow-up on joining an active game

A Mac client received the live stream and open seats but never entered
`StartMatch`. The shared menu code was compiled, yet the call to load its
state template sat inside the Windows cache-lock branch. The stream alone
cannot take the client past the lobby. The online menu has to see `go`.

Reviewed platform conditionals in the combined source list and its local
includes, then compared the startup, file-open, controller and overlay calls
in the two host implementations. The follow-up changes cover these paths.

- Initialize the spectator template after either platform handles its lock.
  The [Mac checks](../../macos.md) read the mounted movie in two states
  on fresh and cached launches.
- Pass the active profile root to the shared roster and PWHL save migration
  code. Its existing backup and eligibility checks still apply.
- Use the shared camera diagnostic and the intermission and leftover-screen
  signals for local controller confirmation. Keep invite clicks out of the
  stock friends screen and check for gameplay before opening the picker.
- Feed player-name sightings from both receive imports to the shared lobby
  picture code. AppKit draws pictures, initials and verified badges in the
  space reserved by the game. Use the shared GM Connected ice and outdoor
  three-on-three decal transforms on Metal.

The host file provider accepts replacements of the registered file size.
The Windows loose-tree path can also resize individual menu logo archives.
That presentation difference remains, as do differences in the native
card customization and chat controls. The local checks cover the state
delivery path. A real relay session and the visual layout in a live lobby
still need verification. The server, late-join state machine, and shared
catch-up logic are unchanged.

## Scope still to verify

No Windows executable or mixed-platform session ran here. Use the baseline
scenario matrix before approving mixed matchmaking. In particular, exercise
live account services, a genuine voice session, observer takeovers, HUT, GM
Connected, save conversion and each PWHL rule. The native overlay uses
different artwork and controls. Windows-specific Discord integration, VP6
recap replacement, loose DDS conversion, keyboard and mouse menu handling
and host diagnostics are outside the shared engine list.

## GitHub runner failures

Six failed checks in the 20 runs reviewed ended before the first step.
[One PR example](https://github.com/rinkside15/Rinkside/actions/runs/51239048723/job/158270727406)
shows a hosted runner acquisition failure. [PR 489](https://github.com/rinkside15/Rinkside/pull/489)
caches work in the separate release workflow. The checks workflow now uses
the release runner image on selected branch pushes and manual dispatch.
It no longer requests a Mac for pull requests. Runner availability still
depends on GitHub.
