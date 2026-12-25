# Windows and Apple Silicon engine parity

**Baseline before the port.** See [the changes and verification results](port.md) for the native build after the repairs.

Audited `upstream/master` at `7beb5939c7b7c00192c611580bf6e09b30364745` on 2026-12-23. This checkout started from local `master` and fast-forwarded on `audit/mac-windows-parity`. It excludes the separate Jailbreak feature work and says nothing about which binary is installed.

**The native Mac game fails to build at this revision.** Even after resolving the build errors, EASHL fights, player message handling, late joins and HUT lineup calculations need attention before signing off on mixed play. The source differences below are verified. Their effects on a running Windows–Mac match remain untested.

- [Build evidence](build-evidence.txt) includes the exact compiler and linker errors and the 65 compilation results.
- [Client source inventory](client-sources.csv) lists each direct repository input, its CMake locations and its role.
- [Hook comparison](hook-check.csv) maps literal Windows source definitions to the Mac client objects. See the limits below.

## Why the builds diverge

Both platforms use the same repository and many of the same game functions. [CMakeLists.txt](../../../CMakeLists.txt#L12) takes a separate Apple path and returns before the Windows source list. Windows adds even some gameplay and online code inside its Vulkan block. [Mac configuration](../../../tools/build/macos/configure.cmake#L45) maintains another list and defines `NHL_OFFLINE_ONLY` for the whole client, including its online code. That flag still removes individual features from files both clients compile.

A recent example is the span from `d5253546` to this revision. Mac added local guests and an include path. Shared sources also gained checkpoint, observer and position calls without the corresponding Mac dependencies. [Mac CI](../../../.github/workflows/macos.yml#L28) builds and tests the launcher and rehearses an update with a dummy game. Those checks can pass with an unbuildable title. This explains how drift can occur on current master without assuming anything about an older port.

## P0 — Restore the native game build

Release arm64 configuration succeeded. Running all 65 client compile commands independently produced 63 successes and two failures.

| File | What failed | Repair direction |
| --- | --- | --- |
| [sim_rng.cpp](../../../online/client/netplay/sim_rng.cpp#L63) lines 67 and 74 | The checkpoint reader and writer cannot see `REX_LOAD_U32` and `REX_STORE_U32`. Including the generated header alone exposes a cast that drops const at line 67. | Provide the memory helpers and a const-correct big-endian read. Preserve the checkpoint word layout. |
| [probe_digest.cpp](../../../online/client/diagnostics/probe_digest.cpp#L110) lines 110 and 173 | Both call Windows `_getpid()`. | Reuse the Apple `getpid()` selection already present at line 274. |

With temporary compiler adjustments on only those two objects, the arm64 link exposed seven unresolved functions. All paths in the next table are relative to `online/client/`. The experiment reused cached guest objects and SDK libraries. No engine files were edited.

| Missing implementation | Mac callers | Windows provider |
| --- | --- | --- |
| `live_score::PositionKnown`, `SetPosition` | `lobby/lobby_positions.cpp:630–644` | `match/live_score.cpp:130–135` |
| `midjoin::Announce`, `OnSeats` | `match/match_rules.cpp:142–144` | `spectating/midjoin.cpp:541`, `spectating/seat_request.cpp:111` |
| `midjoin::Playing` | `netplay/sim_camera_gate.cpp:98`, `netplay/story_barrier.cpp:149` | `spectating/midjoin.cpp:715` |
| `midjoin::AnyJoined` | `netplay/sync_vote.cpp:108`, `match/team_play_lines.cpp:262` | `spectating/midjoin.cpp:752` |
| `observer::Active` | `netplay/story_barrier.cpp:129` | `spectating/observer_session.cpp:228` |

[Mac match startup](../../../shared/app/macos/match.cpp#L20) implements only part of the observer interface. A player already on the ice also needs to know if someone joined. Returning false unconditionally could change sync comparisons or line handling. Share this state with both clients independently of how each platform draws its menus.

## P1 — Mixed-platform play and simulation

Paths starting with a client subsystem below are under `online/client/`.

| Area | Windows behavior missing or partial on Mac | Why to test it |
| --- | --- | --- |
| EASHL fights | Both read game attributes in `match/match_rules.cpp`, including the misconduct rule. [fight_rules.cpp](../../../online/client/match/fight_rules.cpp#L106) tracks Y presses over 60 consumed records and suppresses automatic big-hit and goalie-contact offers. Mac lacks both hooks and the match reset in `spectating/observer.cpp:615`. | The same hit could produce different offers on the two systems. Check the next match too. |
| Ordinary players | [probe.cpp](../../../online/client/diagnostics/probe.cpp#L456) enforces the default 0–11 input slot range even with tracing disabled. Mac counts consumed records separately. [observer.cpp](../../../online/client/spectating/observer.cpp#L426) also checks messages, holds early player traffic until handlers exist and drains it in order. See lines 476 and 653 too. | Joining a busy lobby, changing seats or losing a player can exercise these paths even when nobody watches. |
| Match stability | `match/component_guards.cpp` protects four simulation lookups. `shared/runtime/contact_stack_guard.cpp` handles the 256-contact limit. `shared/runtime/ai_tuning_guard.cpp` and `shared/gameplay/anim_object_guard.cpp` cover loading and faceoffs. These Windows overrides are absent. | A single client can fail during a shared simulation event. Reproduce on the native SDK before choosing a repair. |
| Lobby setup | `lobby/session_settings.cpp` adds Skaters, Club Rules defaults, Ejections and mid-game joining. `match/period_length.cpp:17–48` adds the three-minute menu choice. The test clock is separate. `social/chat_hooks.cpp:179–211` shares rule consumption but gates format sending behind Vulkan. | A Mac joining a Windows game and a Mac creating the same game need separate tests. Shared 3v3 strength and line handling alone do not prove identical settings. |
| Late join and Watch | The Windows `spectating/` implementation covers checkpoints, seat requests, player takeover, departures, reporting and remote viewing. Mac has a player-only adapter. The live score and join UI are also missing. | Existing players, replacements and observers must agree on seats, game time, RNG, line assignments and results after a join. |
| Ultimate Team | All eight `hut/` sources are absent. [online_lineup.cpp](../../../online/client/hut/online_lineup.cpp#L22) matches transmitted club share rounding and uses lineup chemistry on both sides. `hut_boosts.cpp` and `hut_goalie.cpp` affect ratings and starters. | The Windows source records an opening-faceoff failure with different clubs. Validate that case before enabling mixed HUT. Store, coins, prices, favorites and uniforms are separate gaps. |

Shared inputs include network transport and tunnels, Versus pacing and phases, the input queue, deterministic clocks, match RNG, sync voting, camera and story gates, tuner checks, 3v3, overtime, hybrid icing and the local guest code. Some of these currently fail compilation or linking. The Windows serialized-job experiment in `netplay/sim_sync_jobs.cpp` is opt-in. Its absence alone does not establish different default simulation behavior.

## P1 — Leagues, saves and offline rules

**GM Connected and Be a GM.** Mac builds league transport, `gmc32.cpp`, `offline/franchise/bagm32.cpp` and the generated 32-team code through [league.cpp](../../../shared/app/macos/league.cpp#L10). Some generated routines have separate names and depend on Windows callers. [gmc_trace.cpp](../../../online/client/gm-connected/gmc_trace.cpp#L259) calls the salary routine even without tracing. [gmc_fixes.cpp](../../../online/client/gm-connected/gmc_fixes.cpp#L272) invokes the first-advance routine. Both callers are missing on Mac. The same fixes file guards salary-cap records for offline franchises too (lines 210–220) and handles draft order, picks and listeners (548–637). Review membership, team selection and team source guards alongside these paths.

**Roster lifetime and migration.** `gm-connected/gmc32.cpp:95` excludes the GM roster and ice activation calls under `NHL_OFFLINE_ONLY`. `social/friends_invites.cpp:697` skips the ice reset on Apple. [roster_sync.cpp](../../../online/client/match/roster_sync.cpp#L104) skips the Windows check for a still-active online match before restoring the local roster and skips legacy conversion at line 141. Mac does compile roster upgrade and player-type safeguards. The dedicated Windows save migration and conversion units under `offline/rosters/` and `offline/pwhl/` are absent. Use disposable copies to check old saves, end-of-season transitions and roster restoration.

**PWHL.** Upstream Mac omits the offline expansion, including its rules, expanded team IDs, equipment and HUD changes. [Mac configuration lines 110–113](../../../tools/build/macos/configure.cmake#L110) explicitly send two strength-hook calls to the original penalty routines. A launcher setting or a menu asset cannot supply these functions. A separate Windows path in [favorite_team_probe.cpp](../../../shared/frontend/favorite_team_probe.cpp#L206) supplies the 12 league-16 IDs for HUT My Collection. Play Now team selection uses another path. Test collection enumeration separately from Jailbreak and No Escape. These offline rules are outside the current mixed-online test scope.

## P2 — Other client differences

| Area | Coverage and follow-up |
| --- | --- |
| Local co-op and presentation | Both targets now include `social/local_guests.cpp` and Apple allows the position query in `match/three_on_three.cpp:54`. [branding_assets.cpp](../../../shared/frontend/branding_assets.cpp#L829) still excludes co-op, spectator, rank art and ranked team-select changes through line 937. Verify two controllers, side switching and sign-out. |
| Online features | Windows adds kick votes, forfeits, game voice, mute handling and Discord. See `social/chat.cpp:306`, `social/chat_hooks.cpp:201,232` and `network/datagrams.cpp:378`. Mac has text chat, friends and invites. The Windows protocol mismatch and opponents-left messages in `network/version_refusal.cpp` are display changes. Server policy is separate. |
| Cards and menus | The Windows EASHL scorer banner and card toggle, post-match ratings, badges, pictures, name tags, lobby browser, join chooser and Seasons menu changes lack full Mac counterparts. The ordinary broadcast goal presentation is a separate path. Verify favorite team art and schedule, PlayStation prompts and keyboard/mouse menu controls too. |
| Media and mods | Windows has VP6 presentation hooks, broadcast wipe commands, loose DDS conversion and raw memory writes in `offline/mods/mods.cpp:430`. Mac has its own file overlays and shared mod support. Check stock movies, recaps, loose textures and file replacement individually. |
| Recovery and diagnostics | Compare the Windows heap and allocator guards, script stack and menu locks, movie shutdown, job watchdog and replay director lock with the native runtime. Mac uses its own generated replay callback and command reader. Windows crash, capture and profiling tools are separate. Reproduce failures before porting SDK-specific fixes. |

**Native equivalents to keep.** Metal, AppKit social and account screens, SDL input, profile binding, F1 settings and frame pacing have native implementations. Mac generates goalie interference from the same change against its SDK. Windows GPU passes, Vulkan overlays, profile-guided optimization data and OS integrations need platform-specific evaluation. Compare game results, frame times and visible behavior. A missing Windows file alone is insufficient evidence of a missing feature.

## Recommended order and acceptance checks

1. Restore the Mac compile and link, then build both release clients from the same revision on supported hosts. Run a title boot and a full local game. Archive revision, SDK, content version, build logs and binaries' identifiers.
2. Put simulation rules, player message handling, match startup and join state in a common CMake source list. Move player logic out of optional probes and spectator UI. Keep platform interfaces for rendering, audio, input and OS services. Replace broad offline and renderer gates with narrowly scoped feature switches. Require an explicit reason for each target exception.
3. Add a real Mac title build on a private runner with the required game and SDK inputs. Compare configured target manifests and registered gameplay hooks on both platforms. Check feature flags as well as filenames. Preserve the launcher checks.
4. Run the following matrix with identical game content, rosters, tuners and settings. Keep paired logs by game ID, compare simulation digests at matching **consumed input records**, and retain the first mismatch with surrounding input, lineups, RNG and game time. Do not use render frames as the comparison clock.

| Scenario | Acceptance criteria |
| --- | --- |
| Windows–Windows and Mac–Mac controls, then mixed Versus with each side hosting | Complete regulation, a goal and replay, penalties, OT, shootout and rematch at different render caps. Require matching results, record digests and restored local rosters. Exercise a local guest too. |
| EASHL 5v5 and 3v3 created on each platform | Compare lobby defaults, positions, major penalties and ejections. Repeat a big hit and goalie contact with no Y, one Y and both players pressing Y. Compare offers, acceptances and strength after expiry. |
| Late join, leave, replacement and Watch | Join from both platforms, including after a goal. Compare seats, clocks, RNG, sync votes, lines and final reports for incumbents and joiner. Test an early message and handler delay. |
| HUT with deliberately different clubs | Vary backup goalie, chemistry, training and coach. Compare transmitted club shares, ratings, starting goalie and first faceoff through the final result. |
| GM Connected and offline franchises | Test 30 and 32 teams, first advance, retirement, draft, save, exit, reload and roster restoration using copies. Confirm team count, salary data and picks persist. |
| Offline PWHL and client UI | Verify rules on and off, player release, team IDs, cages, HUD and old saves. Check HUT collection separately. Capture cards, video, lobby and input flows on both hosts. |

## Scope and method

The comparison covers this repository's game client. Windows uses the [optimized Vulkan build](../../../tools/build/_build_vk_opt.bat#L47). The count combines `NHLLEGACY_SOURCES` and applicable `target_sources` entries, excluding optional `NHLLEGACY_DET_LOG2` and `NHLLEGACY_IMPORT_TRACE`. Mac uses its executable list cross-checked against Ninja and the actual compile database. The inventory covers explicit repository C++ and Objective-C++ files, including checked-in generated files. It excludes headers, resources, SDK and third-party code, recompiled title units and build-directory generated files.

| Windows inputs | Mac inputs | Both by path | Windows only | Mac only | Unique paths |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 203 | 62 | 56 | 147 | 6 | 209 |

The hook check scans those Windows inputs for literal `REX_FUNC`, `REX_HOOK_RAW` and `PPC_FUNC_IMPL` bodies named `sub_XXXXXXXX`. It compares 604 distinct names against external text definitions from `nm -gU` on the 65 Mac client objects used for the diagnostic link. 296 names had no such definition. This is a review list. Conditional source can produce duplicates or inactive entries, and macro-generated, renamed and indirect hooks can escape the scan. A match does not prove the bodies behave identically. The counts measure code coverage by path or symbol, never the number of missing features.

No Windows build, complete fresh guest rebuild, installed copy comparison, launcher/server audit or cross-platform gameplay run was performed. The build evidence establishes a current Mac blocker. The matrix describes follow-up tests.
