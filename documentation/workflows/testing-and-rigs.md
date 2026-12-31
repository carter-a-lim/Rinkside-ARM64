# Testing and rigs

How RinkSide is tested: the agent rules, the end-to-end (E2E) rigs in `tools/` that boot real game
copies against local servers, the scripted controller (`shared/diagnostics/dev_pad.cpp`), the isolated test drivers in
`tools/`, the match server and Rust tests, the container harnesses for the deploy scripts, and the
`NHL_*` environment switches that exist for tests. Everything here is a PC-side (Windows) workflow; the
rigs run the game, so they need the built game, the game files and a GPU.
Related: [deploy-and-operations.md](deploy-and-operations.md), [../servers/matchserver.md](../servers/matchserver.md),
[../servers/blaze.md](../servers/blaze.md), [../servers/zamboni.md](../servers/zamboni.md),
[../game/probes-and-diagnostics.md](../game/probes-and-diagnostics.md),
[../game/simulation-and-netplay.md](../game/simulation-and-netplay.md), [../tools/python-tools.md](../tools/python-tools.md),
[../online/spectating.md](../online/spectating.md), [../build-and-sdk.md](../build-and-sdk.md).

## Where is ...

| Concept or task | File and symbol |
|---|---|
| The agent testing rules | `AGENTS.md` ("Testing") |
| Two-copy online match rig (Team Play, Versus, observer, Watch, slot switch). Wait for the welcome callback and menu activation. Gated Team Play checks for exactly one key event and the room-list callback on Y before choosing a room. Every Team Play run also fails when the copies logged different rosters (`[match-roster]`) or a copy logged out of step (`[sync-check]` / `[sync-vote]`); `-Env NHL_TEST_CPU_FILL_SKEW=1` checks the EASHL CPU fill seeding (fails with `NHL_CPU_FILL_SEED=0`). | `tools/e2e/otp_match.ps1` |
| Versus on the relay after a stall or outage (client send clock, `online/client/netplay/versus_pace.cpp`): `otp_match -Versus` with `NHL_VERSUS_PACE=0` vs `1`; Player2 suspended 0.5 s every 20 s (`stall`) or a LagSim loss outage (`outage`, `hold`); counts catch-up rounds and Player2's longest Empty run in the relay tick log. 2026-12-15: stall 105 -> 0 catch-up rounds, 3 s outage 422 -> 143, sync check 0 differed. Each run ~4 min; a run that never reaches play is retried once | `tools/e2e/versus_pace_ab.ps1 [-Case stall,outage,hold] [-Pace 0,1]` (`<Out>\ab.txt`) |
| Versus input delay on the relay (`online/client/netplay/versus_phase.cpp`): `otp_match -Versus -Seconds 90` with a LagSim delay (`NHL_DEDICATED_LAG="127.0.0.2,delay=10,jitter=4,seed=1;127.0.0.3,delay=18,jitter=4,seed=2"`), once with `NHL_VERSUS_PHASE=0` and once without; compare `input used X ms after its send` and `[probe] press:` sampled to consumed. A run where Player2 has no controller side (its presses all near 700 ms: the probe then times Player1's) is void for Player2. 2026-12-21: 13 ms less per press, repeats 2.2% -> 0.6% | `tools/e2e/otp_match.ps1 -Versus -Env "NHL_PROBE=1,NHL_VERSUS_PHASE=0"` |
| Team Play input delay on the relay, no game needed (~50 s): stock 66 ms and 32 ms sends against timed ones | `python tools/tests/team_phase/team_phase.py <rinkside-relay.exe> <out dir>` (`result.txt`, `RESULT PASS`) |
| A content release (roster pack + picture packs) before it goes live: the launcher's own sync (`launcher/core/examples/pack_sync.rs`) from a local server onto a fresh install and a copy of an installed game; every file as built, a second sync fetches nothing | `tools/e2e/content_release_check.ps1 -Packs <dir> -Expected <game> -Option <dir> -Installed <game> -Out <dir>` (`<Out>\report.txt`, `PASS`; the fresh install then boots for `pwhl_check.ps1`) |
| Launcher update and Setup download through a flaky connection (cut, 70 s stall, range ignored, cut again; no game, ~2.5 min) | `tools/e2e/update_resume_test.ps1` (`<Out>\report.json`, `PASS`) |
| Match cards on the website's and launcher's Lobbies pages: time left, players under their team with positions, an older game's player, a game without a scoreboard, every card of a grid the same size with all modes on at once; a real match server and headless Chrome (no game needed) | `node tools/e2e/lobby_cards_test.mjs <empty run dir> [<rinkside-match exe>]` (Python server without the exe) |
| Launcher Profile page's name colors (locked ones, picking one, a role's) and banners: a random one every 5 EASHL games, triple click, the reel's result, putting one on, a restart, Blaze down; real launcher and match server, no game, Windows or Linux, ~40 s | `node tools/e2e/launcher_banners_test.mjs <launcher exe> <run dir> [<rinkside-match exe>]` (`result.txt`, `shot-*.png`) |
| Card backgrounds without the game: pictures, vertices, movement, look-alikes, server lists, launcher pictures; any machine, ~20 s | `python3 tools/content/card_previews/card_previews.py check` (`out/card-previews/result.txt`, `sheet.png`) |
| Launcher Enhanced graphics switch: every file changed, none larger, backups, an update putting files back, the same files at an online start (local stand-in server) and an offline one with nothing in `_mods`, an older launcher's files, a file of another version, Off byte for byte; real launcher on copies of real game files (read-only), Windows or Linux, ~3 min | `node tools/e2e/graphics_mod_test.mjs <launcher exe> <run dir> <installed game root>` (`result.txt` `RESULT PASS`, `files.txt`, `shot-*.png`) |
| Launcher Mods page, custom rosters (roster folder + roster save) and Music page: add/order/switch mods, lay-down at Play, pack file put back, `modfiles.txt`, roster save in the profile, WAV trim and replay, SPS import and restore (no game, ~1 min; the installed game lends its music by hard link, read-only) | `node tools/e2e/launcher_mods_test.mjs <rinkside.exe> <run dir> [<game root>]` (`<run dir>\result.txt`, `PASS`, `shot-*.png`) |
| Ranked Versus with a player away from the controller (game copies; stand-in players) | `tools/e2e/versus_afk_queue.ps1`; `tools/tests/test_versus_afk.ps1` |
| Co-op Play a Friend: two friends on one side vs the CPU (and `-OneVsOne`: Play a Friend as before; `-LocalGuest`: Player1 and a second controller on his PC against Player2; `-GameServer`: with a provider, the game must play on the game server, without it the creator hosts after Blaze finds no instance; both checked by an NTOP verdict) | `tools/e2e/coop_friend_versus.ps1` (`<Out>\summary.txt` verdicts, `RESULT PASS`) |
| A profile's roster save through the online roster swap and the main-menu restore, then a menu tour (`-Save <roster save>`) | `tools/e2e/roster_restore_menus.ps1` (`<Out>\summary.txt`, `RESULT PASS`) |
| Keyboard and mouse in the menus (`shared/input/menu_kbm.*`): a light copy with no scripted pad and no controller, real key/mouse events (SendInput) take it past the title screen and move the menus; takes the foreground ~3 min (hands off) | `tools/e2e/menu_kbm_test.ps1 -GameRoot <game> -Dir <dir> -BootSec 75` (`<Dir>
| Controller -> keyboard -> controller in the menus (`shared/input/menu_kbm.*`): a light copy with a virtual Xbox 360 pad (ViGEmBus) and no scripted pad; pad buttons, then real keys/wheel/modifier chords (SendInput), then the pad again; each pad press must reach the guest alone and let go (`NHL_MENU_PROBE` `poll` lines) and no key may stay held; takes the foreground ~3 min (hands off) | `tools/e2e/menu_pad_kbm_switch.ps1 -GameRoot <game> -Dir <dir>` (`<Dir>\result.txt`, `game.log`, `menu_probe.txt`, PNGs) |
| Stays awake (`shared/app/nhllegacy_app.h`, `OnPostSetup`): a light copy runs ~40 s with no input; Windows' system execution state (`CallNtPowerInformation`, no admin) must hold `ES_SYSTEM_REQUIRED` and `ES_DISPLAY_REQUIRED` while it runs and drop them after; release v0.32.4 holds only system (audio), so a pad-only laptop slept | `tools/e2e/stay_awake_check.ps1 -GameRoot <game> -Dir <dir>` (`<Dir>\result.txt`, `game.log`) |
| Chat accents (`online/client/social/chat_filter.*`, the chat box's accent key): a light offline copy in chat echo mode (`NHL_CHAT_ECHO=1`, `NHL_CHAT_ECHO_LOG=1` logs each echoed line as shown, hex); dev pad `say` lines (accented, Cyrillic, zero-width, combining spellings of banned words; French/Spanish/German text) and real keyboard input (Up/Down accent key, Unicode key events) must come back exactly as expected; takes the foreground ~1 min (hands off) | `tools/e2e/chat_accents.ps1 -GameRoot <game> -Dir <dir>` (`<Dir>\result.txt`, `game.log`, `NN_*.png`) |
esult.txt` `RESULT PASS`, `game.log`, `NN_<step>.png`) |
| Null-call guards ([source map](../../CONTRIBUTING.md#crash-fixes)): front-end service emptied at Versus team select, guard off = the reports' crash, guard on = plays; run 3: the team-for-side native's source emptied (answers 7777) and the checked list walk in use, match plays | `tools/e2e/null_guards_e2e.ps1` (`<Out>\results.txt`, `RESULT PASS`, the guard-off crash report) |
| 2026-12-14 crash guards (`shared/runtime/guard_patches.cpp` sites 7, 8; `shared/runtime/script_stack_guard.cpp` pops): a clean Play a Friend run with no guard line, then site 7 (Versus team select service) and site 8 (allocation walk) forced; each match must play | `tools/e2e/guard_sites_e2e.ps1` (`<Out>\results.txt`, `RESULT PASS`) |
| SDL audio device changes: flips the default output device (or, with `-Remove`, disables and re-enables it) under a running light copy; the game must live, write no crash report, and keep its audio session | `tools/e2e/audio_device_switch_test.ps1` (`result.txt`, `switches.txt`) |
| Player-type guard (`sub_829D2918`): Season Mode > GM Options > Free Agents with `NHL_TEST_PLAYER_TYPE=53`; guard on = warning + route done, guard off = the game stops responding | `tools/e2e/menu_bench.ps1 -Commands tools/e2e/player_type_route.txt -Env NHL_TEST_PLAYER_TYPE=53` with a profile past the first-run screens in `<Dir>\profile-template` (`out/e2e-player-type/summary.txt`) |
| EASHL pro photo capture (`shared/media/composite_readback.cpp`, `sub_83621610`): Player1 saves its pro in Edit Pro, the rig extracts the head/body PNGs from the PROFILE save and checks the head (~2 min) | `tools/e2e/pro_head_test.ps1 -Out <dir>` (`<Out>\summary.txt` `result: PASS`, `profile_*_256x256.png`; `-Env NHL_COMPOSITE_READBACK=0` reproduces the blank/garbage photo) |
| 1080p equipment composites (`resolve_downscale_units`, renderer.md 3.1): Play Now loads at 720p (control) and 1080p, each composite readback dumped and checked for a pixel-parity class standing out; the old readback left odd-X/even-Y texels unwritten (dark dot grid on goalie pads) (~8 min) | `tools/e2e/composite_1080p_test.ps1 -GameRoot <game> -Exe <test copy>` (`out/e2e/composite-1080p/summary_<label>.txt` `result: PASS`, `<label>_NN.png`; `-No720` skips the control) |
| EASHL scorer banner (`online/client/match/scorer_banner.h`, renderer.md 7): a CPU-vs-CPU Play Now with `NHL_SCORER_BANNER_ANYMODE=1`; each goal must be detected once by the goal handler, publish a banner at least 1 s before the game's own goal pop-up (with `NHL_HUD_TEXT_LOG=1`; ~8.6 s measured). `bench_playnow.ps1 -Classic` keeps the pad off both teams (LEFT, LEFT, RIGHT, then Yes to "You have not chosen a side"): on a team, its side was never scored on, and the window capture (PrintWindow: the overlay is not in the pad's `shot`) must show the card's yellow GOAL tab where the `card at` log line puts it, and at least one card must sit over its scorer's on-ice point (~8 min). The career line's server side (`goals`/`assists` on `/api/players/<name>/otp`) is checked by `otp_card.ps1 -ServerOnly` (C# and `RINKSIDE_SERVERS=rust`). `-CardOff` plays with Goal cards off: goals detected, no card drawn | `tools/e2e/scorer_banner_test.ps1 -GameRoot <game> [-Exe <build>] [-Goals 2] [-PadSide Away -EmptyNets] [-ForceGoals -RequireOffScorerShot]` (empty nets: 3 goals in ~4 min; `-ForceGoals`: `NHL_TEST_EVENTS` goals with the goalies in net, ~6 min, and `-RequireOffScorerShot` then needs a celebration shot on another player, such as the beaten goalie, whose place line says `shot on another player, hidden` and whose capture has no GOAL tab) (`out/e2e/scorer-banner/summary.txt` `result: PASS`, `banner_<n>_<t>s.png`) |
| Goal camera hold online (`online/client/match/goal_camera.h`, renderer.md 7): a two-copy Team Play match with forced goals, Player1 with the hold and Player2 without: same goals on the same ticks, identical simulation digests, no copy out of step, the hold's length, both windows captured through each celebration. Offline: `scorer_banner_test.ps1` also checks the hold (`-CamHold <s>`, 0 = off) and that each card is readable for at least the hold | `tools/e2e/goal_camera_online.ps1 -GameRoot <game> [-Hold1 2.8 -Hold2 0] [-SkipAt <s>] [-Celebrate]` (`-Celebrate`: human centres score and ride the stick, the same on both copies; ~4 min; `out/e2e/goal-camera/summary.txt`, `goal<n>_p<N>_<t>s.png`) |
| Players' own celebrations after a goal (game/simulation-and-netplay.md 7.1a): an offline Play Now with goals forced while the pad's player has the puck (`goal:user`), another input after each, window captures to 3.2 s, `[test-events] goal +N ticks` lines with his state, animation and controller record. PASS: every goal his, the presses reached the game, at least one celebration of his own (animation 54-59) | `tools/e2e/goal_celebration_test.ps1 -GameRoot <game> [-Presses "RY 32000 1500@0.02+X 1200@1.6",...]` (~1 min a goal + 3; `out/e2e/goal-celebration/summary.txt`, `sheet.png`) |
| Lobby card backgrounds (renderer.md 7, Lobby pictures): two copies on the local servers (`online_test.ps1 -Otp -Count 2`, 1280x720 windows, `-Window ""` for the light ones). The match server refuses a locked (503 without the EASHL line), an unknown (400) and a signed-out equip (401); Player1 is granted Tournament Champion in the database, equips it (200) and their profile names it; both copies go to the Team Play Lobby. PASS: Player2's screen shows Player1's card in it and its own in Classic, Player1's own card in it (`[card-bg] <name> shows <id> (<n> texts)`), all 6 texts of both cards drawn over them, both picture squares on Player2's window capture (PrintWindow, overlay included) are not EA's placeholder and differ | `tools/e2e/lobby_card_background.ps1 -Out <dir> [-Exe <build>] [-Window WxH]` (`summary.txt`, `p1_01_cards.png`, `p2_01_cards.png`, `p2_card_Player1.png`, `p2_card_Player2.png`) |
| EASHL level badge (renderer.md 7 "Level badge"): no Blaze, a local match server signs Player1 in. Run 1: `NHL_LEVEL_BADGE_SHEET=1`, the sheet of 21 badges. Run 2: preview scorer cards every 7 s at levels 1, 20, 40, 60, 80, 100 (`NHL_SCORER_BANNER_LEVEL=cycle`), a window capture of each 1.5 s after its log line, the badge region of each must differ from the last (8x8 colour grid, mean change > 12); then F1 > Profile with a forced line (`NHL_SCORER_CARD_PROGRESS=...,47,300,1320`) must log `[player-level] profile shows level 47 300 / 1320 XP to level 48`. ~3 min | `tools/e2e/level_badge_test.ps1 -GameRoot <game> [-Exe <build>]` (`out/e2e/level-badge/summary.txt` PASS/FAIL lines, `1_sheet.png`, `2_card_lvl<NNN>.png`, `3_profile.png`) |
| EASHL post-match level card (renderer.md 7 "Post-match XP card"): fresh PostgreSQL, Blaze API on, a two-copy EASHL match made short with `NHL_TEST_EVENTS=120:goal:home;240:end` (`otp_match.ps1 -BlazeApi -Database`, test config `EashlLevelSince: 2000-01-01`). Both copies: the goal counted at the same live tick; our card shown over `ProProgressReportScreen`; it counted this game's XP from `?fresh=1` (+N > 0); A took the game to the post-game menu (`PauseMenuScreen`), closed it and it faded out, with no seasons screen or season data pop-up; the window capture while it was up differs from the game's own frame (16x12 grid mean > 20). ~6 min | `tools/e2e/level_card_test.ps1 [-Out <dir>] [-Exe <build>]` (`out/e2e/level-card/summary.txt` PASS/FAIL lines, `card_p<N>.png`, `native_p<N>.png`) |
| Rank card and level card in the game's overlay (renderer.md 7): two copies at once, no server, on `NHL_RATING_CARD_TEST_LINE` and `NHL_LEVEL_CARD_TEST`. PASS: a win, a loss, a promotion, a placement, a revealed rank and a demotion are drawn and leave; the level card levels up to a new tier and fades out; no rank card is drawn while a level card is up. ~2 min | `tools/e2e/progress_cards_test.ps1 -GameRoot <game> [-Exe <build>]` (`out/e2e/progress-cards/summary.txt` PASS/FAIL lines, `rank_<n>_<state>_<a\|b>.png`, `level_<t>s.png`) |
| Card backgrounds sheet (renderer.md 7): no server, `NHL_SCORER_BG_SHEET=1` draws every background as a scorer card and a lobby card in a 1600x900 window, 12 a page, 6 s each; two window captures 1.1 s apart per page. PASS: the log lists every `kBackgrounds` id (read from the source) in order; each lobby card keeps to 4000 vertices (one ImGui draw list holds 65535: past that every card on it corrupts); every pair of cells differs (12x6 colour grid, mean > 12); every cell moves between the captures; the game stays up. ~1.5 min | `tools/e2e/card_backgrounds_sheet.ps1 -GameRoot <game> [-Exe <build>] [-VertexBudget 4000]` (`out/e2e/card-backgrounds/summary.txt`, `sheet_<page>a.png`, `sheet_<page>b.png`, `cell_<id>.png`) |
| Secret card background (Konami code, renderer.md 7): a local match server and a signed-in Player1. F1 > Profile, Y through every card: the secret one never shows; F1 shut, the code on the pad in the game's menus (an extra UP first); the game logs the code, the server unlocks it, the reveal shows; the game restarted (the unlock is the server's), F1 > Profile, Y until it shows, X equips it. The rig toggles F1 until `[overlay] menu open|shut` confirms (the overlay polls the Guide button on drawn frames only) and RBs until `[overlay] page 2`. ~4 min | `tools/e2e/konami_card_test.ps1 -GameRoot <game> [-Exe <build>]` (`out/e2e/konami-card/summary.txt` PASS/FAIL lines, `1_hidden.png`, `2_reveal.png`, `3_reveal.png`, `4_listed.png`, `5_equipped.png`, `game.log`, `game2.log`) |
| Scorer card picker (F1 > Profile, renderer.md 7): a local match server and a signed-in account, the pad opens the F1 menu, pages to Profile, browses the backgrounds and equips one. The match server decides what's unlocked: without Blaze it has no EASHL line, so the challenge ones are locked; Player1 is granted Tournament Champion in its database. Controller: Y next card, X equip. PASS: Classic shown equipped, Frozen Pond shown locked, Tournament Champion shown unlocked, the server took the equip (`server equip tournament_champion: ok`), the settings copy `scorer_card_bg=tournament_champion` and Player1's profile `card_bg` name it | `tools/e2e/scorer_card_picker_test.ps1 -GameRoot <game> [-Exe <build>]` (`out/e2e/scorer-card-picker/summary.txt`, `1_profile.png`, `2_locked.png`, `3_next.png`, `4_equipped.png`) |
| Start the local servers + N game copies, create accounts | `tools/e2e/online_test.ps1` (stop: `-Stop`) |
| Start only the game copies (Blaze already running) | `tools/e2e/online_local.ps1` (with `-Tunnel` it needs `-Tickets`: the tunnel forwards peer traffic only for verified tickets; it warns without them) |
| Same-PC lockstep netplay (the old two-process rig) | `tools/e2e/netplay_local.ps1` |
| Scripted controller commands (`A`, `LX`, `wait`, `shot`, `mark`, `tick`, `say`, `accept`) | `shared/diagnostics/dev_pad.cpp` (header comment is the command reference) |
| Game-run lock (one game window session at a time) | `$Lock` param of `otp_match.ps1`, `three_humans.ps1`, `three_on_three_penalties.ps1`, `four_on_a_side.ps1`, `period_for_skaters.ps1`, `language_test.ps1`; default `%TEMP%\RinkSide-game-run.lock` |
| `penalty_camera_test.ps1` (`-GameRoot` required, `-Exe`, `-Fps 60,240,-1`, `-Standard`, `-Off`; exits 1) | The penalty shot camera follows the shooter alike at every frame rate: one offline match per rate side by side, hidden, about 90 s | `out/e2e/penalty-camera/summary.txt` |
| Poll a growing log fast | `tools/e2e/logscan.ps1` `LogMatch`; its test `tools/e2e/test_logscan.ps1` |
| Shared rig base: lock with stale-lock detection, `Say`/`Verdict`/`Until`/`Send-Pad`, crash / hang / desync watchdogs on every wait, `result.json` | `tools/e2e/rig/Rig.psm1` (`Start-Rig`, `Add-RigCopy`, `Add-RigLog`, `Complete-Rig`; offline copies: `Start-RigGame`, `Wait-RigMainMenu`, `Get-RigScreen`, `Save-RigShot`, `Stop-RigGame`); self-test `tools/e2e/rig/test_rig.ps1` (stand-in copies, no game). Used by `menu_monkey.ps1`, `determinism_check.ps1`; older rigs not moved yet (plan item 1.5) |
| Menu monkey: seeded random walk of the front end, crash / hang / frozen-picture watchdogs, replayable presses | `tools/e2e/menu_monkey.ps1`, blocklist `tools/e2e/rig/monkey_blocklist.txt` (section "Menu monkey" below) |
| Same seed twice = same match (offline determinism) | `tools/e2e/determinism_check.ps1` -> `tools/analysis/digest_compare.py` (section "Determinism check" below) |
| A new Be a GM / Season keeps every AHL player's NHL rights and contract, and the prospects with rights and no club | `tools/e2e/bagm_rights_check.ps1` -> `tools/content/verify_bagm_rights.py` (new league from the installed roster, saved before day one, compared with the roster; `-Mode Season` makes a Season instead; `-Sim <s>` sims the preseason to 2 October, saves again and checks that save (`--simmed`: the league's own signings and trades allowed); `-GameRoot` a full path to a copy without `_mods\db` checks the 2014-15 roster; `-Hold <s>` keeps the game open; documentation/game/bagm-32-teams.md) |
| A 32-team league's Fantasy Draft runs to the end and writes only its tables' new place (stage FD) | `tools/e2e/fantasy_draft_check.ps1` (new Season with Fantasy Draft on (`-Rows`, default 8, on the quick settings screen; `-Explore` takes a shot of each row), the draft simmed; checks `[fantasy-draft] object ...: 32 teams`, the save screen and the canary `NHL_TEST_FANTASY_CANARY=1`; documentation/game/bagm-32-teams.md) |
| Suite result summary, JUnit XML, HTML screenshots and JSONL history | `tools/analysis/suite_report.py`; subprocess self-test `tools/analysis/test_suite_report.py` (hand-made rig artifacts, no game) |
| Run sequential smoke / PR / nightly suites with budgets, retries and machine checks | `tools/e2e/run_suite.ps1`; manifest `tools/e2e/rig/suite.json`; E2E self-test `tools/e2e/rig/test_run_suite.ps1` (stand-in child processes, no game) |
| Freeze report (`shared/diagnostics/hang_watchdog.cpp`): with `NHL_HANG_TEST=<s>` the render thread sleeps 20 s that long into an offline Play Now; the watchdog must write `logs/crash_<UTC>_hang.txt` (next to the exe) naming `sub_83665BC0` in a thread stack, log `[hang] wrote`, and log `[hang] game frames again` once the sleep ends (~7 min) | `tools/e2e/hang_report_test.ps1 -GameRoot <game> [-Exe <build>] [-After 20]` (`[hang-test] PASS`; the report copied to `out\bench\hang-test\`) |
| Watch both teams under CPU control | On the fast path, `bench_playnow.ps1 -CpuVsCpu` centres pad 0 and saves `teams.png` and `confirm.png`. Verify the no-side prompt. Add `-LeaveRunning` to keep the game open and enable real input after the measurement. Reuse the same `-Tag` for subsequent runs to replace the old captures. |
| CPU / fps benchmark of Play Now | `tools/e2e/bench_playnow.ps1` -> `tools/analysis/bench_fps.py`, `tools/analysis/bench_pair.py`; `-PauseMenu` then opens the offline pause menu (`06_pause.png`, `07_pause_down.png`: every stock item down to Exit must show; a START now and then lands while the game ignores it) |
| Presentation clock with launcher services enabled in offline play | `tools/e2e/presentation_clock_e2e.ps1` compares the former unconditional stream clock against automatic queue selection, with no presentation skips after starting lineups. Requires a saved profile with matching `-ProfileName` (default local-rig Player1). Artifacts: `out/e2e/presentation-clock/result.txt`, screenshots, logs and digests. |
| Launch-time and language-picker checks | `tools/e2e/launch_time.ps1`, `tools/e2e/language_test.ps1`, `tools/analysis/launch_time.py` |
| Menu latency benchmarks | `tools/e2e/menu_bench.ps1`, `tools/e2e/menu_online_bench.ps1`, `shared/diagnostics/menu_probe.cpp` |
| Compare two copies' sim state tick by tick | `tools/analysis/digest_compare.py` on `probe_digest_<pid>.csv` (`NHL_PROBE=1`, `online/client/diagnostics/probe_digest.cpp`) |
| Pass/fail of a folder of rig runs from sync records | `tools/analysis/rig_report.py` (test: `tools/analysis/test_rig_report.py`) |
| An updated built-in roster boots, holds the new rows and keeps roster saves loading | `tools/tests/test_roster_update.ps1` -> `tools/content/verify_roster_update.py` (documentation/tools/python-tools.md) |
| Boot smoke test of an installed exe | `tools/tests/smoke_boot.ps1` (test: `tools/tests/test_smoke_boot.ps1`) |
| Discord report channels -> GitHub issues (`IssueBot`): the real bot against stand-in Discord/GitHub/OpenAI APIs | `py online/matchserver/issuebot_rig.py` (`out/issuebot-rig/report.md`, `result.json`); `--bot <rinkside-bot exe> --compare <a Python run's --out>` needs the Rust port to do exactly the same ([../servers/matchserver.md](../servers/matchserver.md), "Report channels to GitHub issues"); `--openai-key-file <file> --out out/issuebot-rig-live` judges with the real OpenAI model (~9 calls) |
| Match server unit/E2E tests | `online/matchserver/test_*.py`, run with `python -m unittest discover -s online/matchserver -v` |
| Leaderboards by period and the leaders' glowing names in the game: both leaderboard screens through their period dropdowns, one copy on local Rust servers | `tools/e2e/leaderboards.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>`: `summary.txt`, `result.json`, a screenshot per step |
| The same on the website, in headless Chrome | `rinkside-blaze-harness leaders --match <rinkside-match> --out <dir> --hold 600`, then `node tools/e2e/leaderboards_page_test.mjs <run dir> <site>`: `result.json`, screenshots in both themes and at a phone's width |
| HUT on the website against the game: one club used from both (coins, bids, buy-outs, packs, listings, at the same moment too), coins and cards counted before and after | `rinkside-blaze-harness hutsite --match <rinkside-match> --out <dir>` (`RINKSIDE_PG_BIN` as the others): `hutsite.json` |
| The HUT page and the home page's tabs, in headless Chrome | the same with `--hold 600`, then `node tools/e2e/hut_page_test.mjs <run dir> <site>`: `result.json`, screenshots in both themes and at a phone's width |
| The HUT lineup changed on the website and in the game at once: each kind of move, refusals, a game that saves an old lineup, both at the same moment | `rinkside-blaze-harness hutlineup --match <rinkside-match> --blaze <rinkside-blaze> --out <dir>`: `hutlineup.json` |
| The lineup editor on the HUT page, in headless Chrome: mouse, touch, keyboard, changes made elsewhere, Equip Best Team, a phone's width | the same with `--hold 600`, then `node tools/e2e/hut_lineup_test.mjs <run dir> <site>` |
| The launcher's HUT tab: signed in, a drag, and that the page can't reach the launcher's own commands | the same site, alone, then `node tools/e2e/launcher_hut_test.mjs <rinkside.exe> <run dir> <site>` |
| A lineup changed on the website or in the F1 menu reaches the running game, and the game's old one never overwrites it | `tools/e2e/hut_lineup_sync.ps1 -Out <empty dir> -GameRoot <game> -PgBin <dir>` (about 5 minutes; no other game may be open): `summary.txt`, a picture of every step |
| Admin dashboard page (/admin) in real headless Chrome | `node tools/e2e/admin_page_test.mjs <run dir> [chrome exe]`: throwaway match server with one admin; checks no script error, dashboard and every tab for the admin, the gate for a non-admin and signed out; writes `shot-*.png`, `result.txt` |
| Controller plugged in after start is player 1 | `powershell -File tools\e2e\late_controller.ps1 -GameRoot <game> -Dir <run dir>`: plugs a ViGEmBus virtual Xbox 360 pad once the language picker is up and drives the boot menus with it alone; checks it is player 1, reaches the main menu, a second pad pressed later does not take player 1, and the game never asks about user 1; writes `late.log`, `result.txt`. Needs ViGEmBus and a `Nefarius.ViGEm.Client.dll` (`-ViGEmClient`; default DualSenseX's copy) and a build with `tools/sdk/rexglue-sdl-player-one-slot.patch` |
| Blaze / relay isolated C# tests | `tools/test_*.ps1` + `tools/test_*.cs` (compiled with `csc.exe`, no test framework) |
| Server replies cannot replace a remembered player address | `tools/tests/test_peer_routes.ps1 -Out out/peer-routes`: tiny native UDP harness, no game/audio/GPU; `result.txt`, `compile.txt`, executable and source/executable hashes in `sha256.csv`. Run at idle priority and one-CPU affinity for minimal impact. |
| Rust launcher / node tests | Run `cargo test --release --workspace -q` separately in `launcher/` and `online/rust/` |
| Rust node end-to-end against real relays | `tools/tests/test_orchestrator_e2e.ps1` / `.cs` |
| Black-box relay checks and benchmark (C# or Rust relay) | `online/rust/crates/relay-harness` (section 9, "Relay harness") |
| A server update over matches in progress (setup.sh, nhl-blaze-deploy, rollback) | `tools/deploy/test/switch.sh <old package> <new package> <harness folder>` as root in WSL or on Linux (systemd-container, debootstrap): a throwaway Ubuntu with real systemd and PostgreSQL, no network; about 95 s; `$WORK/results.log` and each service's log. The Docker one for the C# server is `slots.sh` |
| The Rust harnesses on Linux | Docker commands in section 10, "The Rust harnesses on Linux (Docker)"; results and glibc in [../servers/rust-linux.md](../servers/rust-linux.md) |
| Blue/green deploy script tests in containers | `tools/deploy/test/slots.sh`, `tools/deploy/test/staging.sh` |
| Blaze handlers over the real protocol: before sign-in, signed in, connection dropped mid-command; HUT viewCards list kinds; no handler exception in the server log | `tools/tests/test_blaze_protocol.ps1`, `tools/tests/test_blaze_protocol_client.cs` (throwaway database on the portable PostgreSQL, port 16867; artifacts in `out/blaze-protocol-<time>`) |
| Hockey Ultimate Team's menus in the game: hub (no Team of the Week item), Stats > Leaderboards and Challenge Team on a row, Friends Records, Player Statistics, Team Overview; fails on a refused or unknown CardHouse/Stats request or a missing screen (on a running rig: `online_test.ps1 -Keep`, `online_local.ps1 -DevPad`, a club made) | `tools/e2e/hut_menus_e2e.ps1` (artifact `out/hut-menus/<date>/`: a screenshot a step, `sheet.png`, `report.md`) |
| Legacy cards play with the shipped game's ratings (`-Watch`: a third copy spectates the HUT match, with the same teams and in step): two copies make HUT clubs, six Legacy cards go into the lineups, an online game is played; fails unless both copies give all six the same original ratings and the sync check finds no difference | `tools/e2e/hut_legacy_ratings.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>` (about 5 minutes) | `<Out>/summary.txt`, screenshots, both logs |
| An AFK Single Player HUT game pays no coins, a played one does: two copies play a game at once, two of the cases AFK, AFK locked to goalie, a looped macro and playing as goalie (`-Cases`); fails unless all but the last show and are paid 0 and playing its award. `-Cases limit`: a club with 500 coins left of the day's offline limit is paid 500 and told so (about 10 min a run) | `tools/e2e/hut_afk_coins.ps1` |
| HUT's gear tabs and Equip Best Team in the game: a new club is given jerseys, logos, arenas, better players and a coach, equips from My Collection's Logos and Jerseys tabs and My Team's four gear pages, then presses Equip Best Team; fails unless each changes only its own item, the squad is the best 20 and the coach, all the club's own (another club owns better ones), and nothing crashes | `tools/e2e/hut_gear_tabs.ps1 -Out <empty dir> -GameRoot <game> -PgBin <dir>` (about 5 minutes) |
| Coins earned outside HUT reach the club from the main menu's Redeem Coins: a whole Play Now game, X, Redeem Coins, a new club; fails unless the server pays the balance once with no further choice, the club has it in the database and nothing is left after a restart. `-Stock`: the shipped menus, which must fail | `tools/e2e/hut_redeem_coins.ps1 -Out <empty dir> -GameRoot <game> -PgBin <dir>` (about 5 minutes) |
| A player away in an online HUT match is warned, taken out, and loses without coins: two copies make HUT clubs and are matched, one lets go of the controller, the other plays; fails unless the loss counts once (club and season), no coins are paid, and the other stays, is told and wins. `-AfkSeconds` over 240: the winner is paid too | `tools/e2e/hut_afk_disconnect.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>` (about 5 minutes) |
| A player away in the other online modes is warned, taken out and loses: `mate` and `alone` (EASHL, three copies, 2 against 1: a teammate, or the other team's only player, is away; the others play on identical, the loss is kept at the position, `alone` also gives a walkover), `versus` and `shootout` (a forfeit on the match server) (`-Cases`) | `tools/e2e/afk_kick.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>` (about 5 minutes a case); one case alone: `three_humans.ps1 -Afk 2`, `otp_match.ps1 -Versus -Afk` |
| Blue/green slots on this PC (processes, no Docker) | `tools/tests/test_slot_processes.ps1`, `tools/tests/test_slot_client.cs`, `tools/tests/test_slot_matchserver.py` |
| CI definitions | `.github/workflows/ci.yml`, `ci-linux.yml` |
| Test-only environment switches | section "NHL_* test switches" below |
| Existing prose on test speed / spectating tests | `documentation/workflows/test-speed.md`, `documentation/workflows/test-speed-bench.md`, `documentation/workflows/test-speed-online.md`, `documentation/online/spectating-test-plan.md` |

### Menu monkey

`powershell -ExecutionPolicy Bypass -File tools\e2e\menu_monkey.ps1 -Seed 3 -Steps 300` boots one offline copy
(`Start-RigGame`: a copy of the profile template, default `out\menu-latency\profile-template`, light settings, fast
boot) and presses seeded random buttons, weighted toward A and the d-pad, with B weighted up on screens already seen
a lot. Every press runs the `Rig.psm1` watchdogs. The screen comes from the screen manager's ActionScript trace
(`NHL_APT_TRACE`): `changeMainScreen() [sScreenId, objContextData] <id>` on each change, `loadMenuData <name>` for
menus (`menu:<name>`), `[stdPopup] showByObj: strId = <id>` for popups (`popup:<id>`). The walk:

- backs out of screens in `monkey_blocklist.txt` (online flows, which need servers; the boot flow takes START);
- marks the last two screens before a match as sinks and backs out of them 85% of the time after that, so one match
  does not eat the run; a match it does enter is played with random presses, then rebooted after `-MatchSec` (90);
- after 30 presses on one screen tries B, B, START; after 3 such escapes it reboots;
- treats an exit with code 0 (Exit Game) as a quit and reboots; any other exit, a crash file, `[FATAL]`, a silent log
  (60 s) or a frozen picture (30 s with no fps >= 1) fails the run.

Artifacts in `-Out` (default `out\monkey\s<seed>-<time>`): `presses.txt` (every press, pause and `#boot` as sent:
`-Replay presses.txt` replays it), `coverage.json` (screens with visits / presses / first step, stats, and the front
end's own `[ACTIONSCRIPT_ASSERT]` lines with counts: not failures, retail logs some, but a new one is a lead),
`repro.txt` on a failure (seed, step, screen, last 25 presses, the commands to rerun), `crashes\`, `boot-<n>\`.
A replay repeats the presses and their pauses, not the game's own timing, so a crash that does not come back on
replay is timing-dependent: rerun the seed a few times.

### Determinism check

`powershell -ExecutionPolicy Bypass -File tools\e2e\determinism_check.ps1 -Seed 1 -Seconds 30` plays the same seeded
Play Now match twice (the `bench_playnow.ps1` fast-path switches: `NHL_DET_TICKCLOCK`, `NHL_DET_RNGSEED`,
`NHL_DEV_BENCHSEED`, `NHL_DET_CAMGATE`, `NHL_PROBE`; intro skipped by `tick` presses; no press in live play) and runs
`tools/analysis/digest_compare.py` on the two `probe_digest_*.csv`. FAIL when the full hash or any group column differs, or
when fewer than 80% of the expected ticks are common. A build that cannot repeat a match on one PC will desync online;
this catches it in ~4 minutes without servers. `-Exe2 <exe>` uses another build for run 2, to prove a compiler or flag change does not change the match. The script sets `NHL_DET_STORYPIN=120`
(`online/client/netplay/story_barrier.cpp`, offline only): the presentation before a faceoff (STORYTELLER, PRE_FACEOFF) ends a fixed
number of A ticks after its first readiness call. Without it the scripts' own end decides, which a load hitch can move by a tick, and
one build could play two matches from one seed (2026-12-22, seed 5: the same exe twice failed; with the pin seeds 5 and 7 pass).
`bench_playnow.ps1` does not set it, so some runs there still play another match (24 of 74 seed 1 runs that day) and are left out of the comparison; pass
it with `-Env` to both builds to avoid that. Artifacts: `run-1\`, `run-2\`, `compare.txt`, `result.json`.

### Suite runner

Run `powershell -NoProfile -ExecutionPolicy Bypass -File tools\e2e\run_suite.ps1 -Tier smoke`
from the repo root. Tiers are `smoke` (default), `pr`, and `nightly`. Supply `-Exe`, `-GameRoot`,
and optionally `-Profile` and `-Seed` (default 1) for game scenarios. Without a build, those
scenarios record SETUP, never PASS. `-Only name,name` selects scenarios within the tier;
for seeded scenarios either the base name or an expanded name such as `menu-monkey-nightly-s2`
works. `-Out` defaults to `out\suite\<tier>-<yyyyMMdd-HHmmss>` and must be empty to prevent
stale artifacts. `-Manifest` selects another manifest; `-NoReport` skips report generation.

The manifest `tools/e2e/rig/suite.json` lists repo-relative scripts, arguments, tiers, budgets in
seconds, whether they open game windows (`game`), whether they need generated results (`legacy`),
and the number of retries after exit 1. `python: true` invokes `py` instead of Windows PowerShell
5.1. Argument placeholders are `{out}`, `{exe}`, `{gameroot}`, `{profile}`, and `{seed}`.
`seeds: [1,2,3]` expands a scenario into three runs with `-s1`, `-s2`, `-s3` names.
The initial manifest includes the rig, logscan and reporter self-tests, menu monkey smoke/nightly,
determinism and GM Connected (nightly; it needs `out\gmc-template.json.gz` and the Rust servers built for release). The game scripts are maintained separately. Logscan's self-test exits 1 on failure.

Runs are sequential because game rigs share a PC and the rig module's game-run lock. Before the
first game scenario, `machine.txt` records build paths, free disk space (must exceed 5 GB), and
whether this exact `nhllegacy.exe` is already running. A running copy is left alone and game
scenarios receive SETUP. Each scenario keeps `console.txt` and its artifacts in `<Out>\<name>`;
retries use `attempt-2`, etc. Stdout and stderr are captured separately, then stderr is appended
to `console.txt` (stream ordering is not interleaved). At budget plus 60 seconds the child process
tree is killed with `taskkill /T /F`, with `over budget, killed` recorded. Non-legacy runs without
`result.json` stay missing so the reporter can diagnose a death before `Complete-Rig`.

`suite.json` in the output folder is atomically updated after every scenario with relative run
directories, attempt records, timing, budgets and classifications: `pass`, `hard`, `intermittent`,
`setup`, or `missing`. A later pass never erases the first failed attempt: intermittent failures
still fail the suite. Exit 2 is not retried. Legacy results use PASS for exit 0 and FAIL for every
other exit, with an `exit code 0` check and the last 20 console lines on failure. Thus a legacy
exit 2 has setup classification but its FAIL result still makes the report fail; runner-generated
machine/setup results use SETUP. Existing native results are retained, with failure annotation
if a process fails or is killed after writing PASS.

By default the runner invokes `py tools\analysis\suite_report.py`, producing `<Out>\junit.xml`,
`<Out>\report.html`, and appending `out\suite\history.jsonl`. It prints the HTML path and returns
the reporter's exit code: 0 for PASS, 1 for any FAIL/missing result, 2 for SETUP without FAIL.
`-NoReport` uses the same precedence. On this machine set `$env:PY_PYTHON = '3.14'` before using `py`.

Verify with `powershell -NoProfile -ExecutionPolicy Bypass -File tools\e2e\rig\test_run_suite.ps1`.
It uses real child scripts (including a hung process tree), takes about a minute, and retains
its manifests, stand-ins, suite checkpoints, captured output and reports under the printed
`out\suite-runner-selftest-<id>` folder as repeatable evidence.

### Suite reports

Run `py tools/analysis/suite_report.py <suite folder> --junit report.xml --html report.html --history history.jsonl`.
It recursively reads `Complete-Rig` results and uses a top-level `suite.json`, when present, for scenario
names, order, retry attempts, classification and budgets. Missing or malformed results fail visibly.
The HTML opens from disk with relative screenshot, artifact and copied-crash links; failed scenarios
appear first. History appends one record per run and prints the last 20 runs' non-pass rate per scenario.
The stdout summary is always printed; exit codes are 0 for all PASS, 1 for any FAIL (or output error),
and 2 for SETUP failures without FAIL. Run `py tools/analysis/test_suite_report.py` to verify the reporter;
add `--keep` to retain scratch inputs, JUnit XML, HTML and history as repeatable evidence.

`menu_bench.ps1` appends controller commands using a write-only file stream with
read/write/delete sharing, matching the online rig. This avoids PowerShell
`Add-Content` failing with "Stream was not readable" while the game reads the pad
file. Writes still retry transient sharing failures.

`three_humans.ps1` checks the story barrier logs: after the opening faceoff no
stoppage may open on the 30 s fallback (0.31.5 did after almost every stoppage),
and with `-OnlyP1Skips` only Player1's copy may log `skipped here`. Idle pads skip no
stoppage, so `-SkipStoppages` has every copy (only Player1 with `-OnlyP1Skips`) press A every
2 s during play, as players skip replays; three copies did not reproduce the 9-player 0.31.5
freeze, which was found from player logs.

`three_humans.ps1 -Waiting` (implies `-OnlyP1Skips`) checks the waiting list (`online/client/match/waiting_players.h`):
once Player1 has skipped the pre-game story every copy must log `[waiting] skip: waiting for` Player2 and
Player3. Periods are 30 s (`NHL_TEST_PERIOD_SECONDS`); at the 1st period's end Player1, then Player2, then
Player3 press A through the story and intermission (Team Play's START menu is a personal pause; only the
intermission waits for everyone), and the `[waiting] resume:` lines must go Player2+Player3 > Player3 > nobody on Player1's copy (Player3 > nobody on
Player2's, none on Player3's). Window shots `p<N>_win_waiting_*.png` show the names; a shot that fails to save is its own FAIL (GDI+ needs the full path).

Every copy also runs `NHL_LIVE_SCORE_LOG=1`: the period in its `[live-score]` lines must never go back, and no
faceoff may load a relay checkpoint whose take tick is more than 60000 from its own (0.31.5/0.31.6 loaded the 1st
period's opening checkpoint after each intermission). The relay answers checkpoints only with
`NHL_DEDICATED_OBSERVER_KEY` set in the rig's shell (production sets it); without it every copy logs `no agreement`
and the agreement is not tested. Use `-PlaySeconds 540` to get past the first intermission. That case allows 360 seconds from lineup setup to the
first faceoff (150 seconds normally), so a full presentation on low-resource
copies can progress without the rig forcing it forward. The existing shared
stuck-presentation fallback remains active; inspect the gate log to distinguish
it from natural completion. Raw digests are retained as `probe_p<N>.csv` beside
the comparisons, so later runs cannot erase the evidence.

## 1. Rules (`AGENTS.md`)

The whole file is three rules:
- Never write unit tests after writing the code.
- Prefer E2E tests as the only testing mechanism; use them to verify complex features. At the end of an E2E
  test, produce a verifiable, repeatable artifact (the rigs do: `summary.txt` with PASS/FAIL lines, logs,
  screenshots, digest comparisons).
- If a system must be tested in isolation, first write down every way it could fail, then write the code.

Consequence in the tree: most tests are either a rig that runs the real game (`tools/`) or an isolated driver
built around one class (`tools/test_*.cs`) whose header lists the failure modes it pins. The user's global
rules additionally require a failing test before a bug fix and running the code before reporting done.

## 2. Shared conventions of the rigs

- Run from the repo root with `powershell -ExecutionPolicy Bypass -File scripts\<rig>.ps1 ...`. Every rig takes
  `-Exe` (game program relative to the repo or absolute; default `out\build\win-amd64-vk-opt\nhllegacy.exe`, the
  optimized build, except `online_test.ps1` / `online_local.ps1`, `music_check.ps1`, `verified_badge_test.ps1`,
  `winter_rink_test.ps1` and `rink_shots.ps1`, which default to the dev build `out\build\win-amd64-vk-ffx\nhllegacy.exe`) and usually `-GameRoot` (the game files; default the `game\`
  junction beside the exe). The game takes `--game_data_root`, `--user_data_root`, `--cache_root`, `--log_file`.
- Per-copy working dirs: `out\online-local\p<N>\` holds `user\`, `cache\`, `nhllegacy_p<N>.log`, `pad.txt` (the
  scripted-controller command file), screenshots (`*.png`) and probe files. Servers live in `out\online-test\`
  (`matchserver.db`, `matchserver.log`, `blaze\blaze.log`, `pids.txt`, with `-Slots` also `blaze-b\`,
  `redirector\`, `tunnel.log`, `active-slot`).
- Verdicts: rigs write `<Out>\summary.txt` (or `<Dir>\summary.txt`): timed step lines
  (`[otp-match   12s] ...`) and, at the end, `result: PASS|FAIL in N s` followed by one `PASS|FAIL <check>[: detail]`
  line per check. The helper pair is `Say` / `Verdict` (copied into each rig, not shared). The last verdict is
  always `run completed` (the script reached its end without throwing); a throw is logged as `FAILED: <reason>`.
- Waiting: rigs poll the game logs and `out\online-test\blaze\blaze.log` every 0.5 s with `LogMatch`
  (`tools/e2e/logscan.ps1`: keeps a byte offset per (log, pattern), reads only new whole lines, case-insensitive,
  tolerates a log being written; `-Last` returns the last match). `Until <what> <max s> { cond }` fails the run and
  saves `p_99_stuck.png` on timeout. A `-Budget` (seconds from taking the lock) aborts a run that overruns.
- Light copies: `NHL_TEST_LIGHT=1` (the rigs set it; `-Env NHL_TEST_LIGHT=0` for full speed) makes
  `online_local.ps1` run each copy with `NHL_VK_FULLSCREEN=0`, `NHL_VK_WINDOW=640x360`, `NHL_VK_SS=1`,
  `NHL_VK_SHADOW_FILTER=0`, `NHL_VK_SHADOW_BLUR=0`, below-normal priority, and tiles the windows side by side
  (a covered window's presents stall). They also get a 1920x1080 guest video mode: from the window's 640x360 the SDK
  makes 640x480, a 4:3 picture, which put the overlay's cards and pictures off the menus they sit on.
- Silent and unseen copies: every script that starts the game sets `NHL_MUTE=1` unless it is already set
  (`$env:NHL_MUTE = "0"` before a run to hear the copies). `$env:NHL_HEADLESS = "1"` before any pad-driven rig runs its copies
  cloaked (unseen but drawn as usual), without taskbar buttons or focus (env-vars.md).
- Rust servers: `$env:RINKSIDE_SERVERS = "rust"` before any rig that starts its servers through `online_test.ps1`
  runs `rinkside-match` and `rinkside-blaze` (and, with `-Otp`, Blaze's `rinkside-relay`) from
  `online\rust\target\release` in place of `matchserver.py` and `blazeserver.exe`, with the same flags, config
  and database (build them with `cargo build --release -p rinkside-match -p rinkside-blaze -p rinkside-relay`).
- Faceoff agreement: `online_test.ps1 -Otp` sets `NHL_DEDICATED_OBSERVER_KEY` (unless already set) for Blaze, so
  its relay opens the TCP port that answers the players' faceoff checkpoints (`RSC1 2`), as online. Until 2026-12 no
  rig set it: no copy got an agreement and one whose opening checkpoint differed split at puck drop.
  `three_humans.ps1` checks `Player<N>: the relay agrees every faceoff checkpoint`.
- Copy identities (`online_local.ps1`): copy N has `NHL_ONLINE=1`, `NHL_ONLINE_IP=127.0.0.(N+1)`,
  `NHL_PROFILE_NAME=Player<N>`, own user/cache dirs, `NHL_INPUT_FOCUS=1` when there are several copies and no `-Pad`
  (only the window in front reads a real controller), `NHL_VK_BACKEND=1`. 127.0.0.1 is skipped on purpose (DirtySock puts
  127.0.0.1 on the wire for the remote peer; `online/client/network/datagrams.cpp` only redirects it on non-127.0.0.1 copies).
- Two builds in one match: `NHL_TEST_P<N>_EXE=<path relative to the repo>` (`online_local.ps1`) runs copy N on that
  build, the others on `-Exe`, e.g. the profile-guided build against a normal one.
- Test accounts: `online_test.ps1` registers `Player1..PlayerN` on its fresh match server with password
  `online-test` (a test-only value) and gives each copy the session token (`NHL_ACCOUNT_TOKEN`).
- Env overrides: `-Env "K=V,K=V"` on `otp_match.ps1`, `bench_playnow.ps1`, `launch_time.ps1` sets extra variables
  for the copies. `otp_match.ps1` sets `NHL_FPS_CAP=60`, `NHL_TEST_LIGHT=1`, and (Team Play) `NHL_APT_TRACE=1` before
  applying `-Env`, so `-Env` wins.
- Fast boot: copies whose profiles are past the first-run prompts boot with `NHL_FAST_BOOT=4` (guest clock x4
  until the main menu, `shared/app/fast_boot.cpp`); off for `-Observer`. A never-run profile gets the first-run prompts
  walked first.

### Local test paths

The PostgreSQL rigs accept `-PgBin`, then check `PG_BIN`, then look for `initdb.exe` on `PATH`.
The audio device switching rig defaults to the development build in `out/build/win-amd64-vk-ffx`.
Pass `-Exe` for another build.

### The game-run lock

To share a different lock location, set `RINKSIDE_RIG_LOCK` for all sessions or pass `-Lock` explicitly.

Only one rig may have game windows up at a time (windows, GPU, focus, shared fixed ports). The lock is a file
`%TEMP%\RinkSide-game-run.lock`: a rig creates its folder if missing, then the file exclusively (`New-Item -ItemType File`),
retrying every 15 s while it exists and throwing after a deadline (2 h; `language_test.ps1` and `ps_button_icons.ps1`
30 min), and deletes it in `finally` after the games and servers are
stopped (`otp_match.ps1` frees it before post-processing). `-Lock ""` disables it. Rigs that take it:
`otp_match.ps1`, `three_humans.ps1`, `four_on_a_side.ps1`, `period_for_skaters.ps1`, `room_format_label.ps1`, `otp_card.ps1`, `club_3v3.ps1`, `language_test.ps1`, `save_guard_test.ps1`.
Rigs that do NOT take it (so do not run them while another rig is up): `bench_playnow.ps1`, `launch_time.ps1`,
`menu_bench.ps1`, `menu_online_bench.ps1`, `music_check.ps1`, `verified_badge_test.ps1`, `rink_shots.ps1`,
`winter_rink_test.ps1`, `present_probe.ps1`. A stale lock after a crashed rig must be deleted by hand
(`documentation/archive/perf-cpu-notes.md` "Measuring" and `documentation/online/spectating-test-plan.md` mention the lock). `online_test.ps1`
itself kills every `nhllegacy` process whose path is under the repo folder (`<repo>\*`, not a sibling checkout) when it
starts (and on `-Stop`), and the PIDs in `pids.txt` only when the process is `blazeserver`, `py`, `python` or `nhllegacy`
and started before the file was written. `present_probe.ps1` closes only copies of the build `bench_playnow.ps1` runs.

## 3. `tools/e2e/otp_match.ps1` - the main online E2E rig

Unattended two-copy Online Team Play match: starts the servers and two game copies via
`online_test.ps1 -Otp -Count N`, drives both through Community > Lobby > Team Play Lobby with scripted pads, Player1
creates a session, Player2 joins, opposite sides, ready, play for `-Seconds`, then stops everything and copies logs,
probe digests and screenshots into `-Out`.

Steps are gated on the copies' front end (`NHL_APT_TRACE=1`: presses each menu as soon as the screen takes input)
and Blaze's log (title passed, signed in, room, session created/joined, "All players are done loading",
`game N: play started`). `-Versus` is gated up to the session join (fixed presses once landed on Online Versus's quick
match) and uses fixed waits for Select Teams and Select Jerseys; `-ClassicMenu` uses fixed waits throughout, sized for
the optimized build on an i7-8700K.
`-Churn "<steps>"` with `-Copies <n>` plays one match in which copies join, leave, crash and come back, step by step,
and stops at the first thing wrong (a copy out of step, a join that never comes in, a pause menu that does not open):
`-Copies 4 -Churn "join 3 H:LW, 4 A:RD; leave 1; join 1 A:C; kill 3; boot 3; join 3 H:RD"`. Always add
`-Picks "LD,RW" -ChangeTeams 3` or the like: two centres on the first two teams hide what joins get wrong. The steps are listed at
the top of `tools/e2e/rig/churn.ps1`; `watch`, `cameras`, `dropin`, `unwatch` and `room` cover spectating. A whistle every 45 s of play (`NHL_TEST_WHISTLE`) brings joiners in quickly;
`-Env "NHL_TEST_SLOTS=4,NHL_DEDICATED_TEST_SLOTS=4"` reaches the reuse of a leaver's slot in a few joins.

A joiner's teams and lines: `-Copies 3 -BlazeApi -Churn "join 3 H:LW; wait 330" -Picks "LD,RW" -ChangeTeams 3 -Budget 900 -Env "NHL_TEST_WHISTLE_MINOR=1"`
calls a minor at each whistle, so the joiner plays short-handed faceoffs. The Before runs are without the fix and must fail with `sync mismatch`:

| Case | Before | After |
|---|---|---|
| Joined after the first faceoff | add `NHL_JOIN_LINES=0` to `-Env` | as above |
| Joined before it | the same, and `$env:NHL_TEST_P3_ENV="NHL_TEST_JOIN_OPENING=1,NHL_JOIN_TEAMS=0"` | `$env:NHL_TEST_P3_ENV="NHL_TEST_JOIN_OPENING=1"` |

`$env:NHL_TEST_P<N>_GAME=<dir>` gives copy N its own game files. With Enhanced graphics on for Player1 only (a game folder whose
`_compiled` has the switch's 151 files), the run above must PASS: the look may not reach the match (2026-12-29: PASS, 240 s after the join).

`-Churn` needs `-BlazeApi` with the Rust servers: without it Blaze has no observer key and refuses every join ("this match takes no joins").

The copies show the game's own screens, as players have them: `otp_match.ps1` and `three_humans.ps1` set
`NHL_FULLSCREEN_MENU=0`, and Player2 joins from Player1's actions in the room's list (**Join Game Session**). Only the
switches that drive the RinkSide full-screen lobby turn it on: `-PointerMenu`, `-CustomLobby`, `-SessionGrid` and
`-FormatSwitch` (or `-FullScreenMenu` for any run) here, `-PlayerRoom` in `three_humans.ps1`.
During play each copy skates a different move pattern (`LX/LY/A/X` + `wait 1760`, 8 s a loop) and presses A every 2 s
through the intro to skip it.

Parameters (all in the script header):

| Param | Meaning |
|---|---|
| `-Out <dir>` (required) | results folder: `summary.txt`, `shots\p<N>_*.png`, copied logs `nhllegacy_p<N>.log`, `blaze.log`, `p<N>_probe_digest_*.csv`, `digest_*.txt` |
| `-Exe`, `-GameRoot` | build and game files |
| `-Seconds` | seconds of play after the intro (default 60; 180 with `-Observer`/`-WatchAt`; 20 after a `-SwitchAt` switch) |
| `-Env k=v,...` | extra env for both copies, e.g. `NHL_PROBE=1,NHL_DET_SYNCJOBS=1` |
| `-Lock`, `-Budget` | lock file; abort after N s from taking it (default 570; 660 with observer/watch) |
| `-Versus` | Online Versus on the dedicated relay: both search Ranked Quick Match from Online Versus Play (gated on `matchmakingscreen.big`, Blaze `match:`), then A on both until `loadingscreenhub.big` (Select Teams, Select Jerseys; `online_test.ps1 -VersusRelay`); the patched 2-player comm is on by default (`NHL_VERSUS_REPEAT=0` in `-Env` turns it off) |
| `-Observer` | third copy that watches (`documentation/archive/netcode-research/observer-spec.md` section 12): random `NHL_DEDICATED_OBSERVER_KEY` for Blaze and relay; rig mints an observer via `POST http://127.0.0.1:8082/nhl14/observers` (header `X-Observer-Key`, body `{"player":"Player1"}`), starts copy 3 at 127.0.0.4 (profile `out\online-local\p3`) with `NHL_OBSERVER=1`, `NHL_OBSERVER_TOKEN`, `NHL_OBSERVER_STREAM`, `NHL_OBSERVER_MODE`; it walks its own menus (`online/client/spectating/observer_walk.cpp`), no pad presses from the rig. Digests of p1/p2/p3 are compared pairwise (`digest_p1_p2.txt`, `digest_p1_p3.txt`, `digest_p2_p3.txt`) with `tools/analysis/digest_compare.py` |
| `-ObserverJoinAt <s>` | start the observer this many seconds into play (mid-match join) |
| `-Leave` | after `-Seconds` of play both players leave from the online pause menu (DOWN, A must open the quit prompt, `QuitConfirm` in the log; `shots/p<N>_pause.png` shows the menu): catches a pause menu missing Exit (0.33.0). With `-Env NHL_FORFEIT_TEST=1` the menu is Resume, Forfeit, Exit and the same presses must open `RS_FORFEIT` instead. The final "Blaze ended game" check waits for a C# Blaze line (`drain: game N ... done`) the Rust Blaze does not log, so it fails under `RINKSIDE_SERVERS=rust` |
| `-WatchAt <s>` | the website Watch path (`documentation/online/spectating-test-plan.md` 5.1): Player3 signs in and idles in the main menu; at that time the rig logs in to the match server as Player3 (`POST :8470/api/login`) and calls `POST /api/spectate` with the game id; the copy spectates through Blaze with no `NHL_OBSERVER`. Sets `RINKSIDE_BLAZE_API` and `RINKSIDE_OBSERVER_KEY` for the match server |
| `-PeriodMinutes <n>` | Blaze's `NHL_TEST_PERIOD_LENGTH` and every copy's `NHL_TEST_PERIOD_SECONDS` (60 x n): the attribute alone leaves the game clock at 20 real-time minutes a period. 1 = three 1-minute periods; a tie still goes to overtime (1 min) and a shootout, which the to-the-end moves try to settle (skate up and shoot every other 8 s) but often don't |
| (any `-Versus` run) | verdict: the game's `NTOP` in Blaze's log is `CLIENT_SERVER_DEDICATED` (every online mode on a game server), `CLIENT_SERVER_PEER_HOSTED` with `-Direct` / `-PeerTunnel`; the verdict line also has Blaze's `topology asked ..., mode N` (the Online Shootout is mode 2) |
| `-Direct` | (implies `-Versus`, `-Tunnel`) peer hosted over the direct path: `RINKSIDE_PEER_FAR_MS=0` (Blaze picks peer hosted whenever the direct probe answers) and `NHL_DIRECT=force` on the copies; play gated as `-Shootout`; verdicts: Blaze chose peer hosted, each copy logged `game traffic direct`. Use with `-ToEnd -PeriodMinutes 1` for the digest verdict |
| `-PeerTunnel` | (implies `-Versus`, `-Tunnel`) the baseline for `-Direct`: Blaze `VersusOnGameServer: false` (`RINKSIDE_VERSUS_PEER=1`) and `NHL_DIRECT=0`: peer hosted through the tunnel, as before game servers. Peer-hosted Versus digests split about 31 s after kickoff on this path too and re-converge (run `peer-tunnel`, 2026-12-11: same columns puck/state/ad_a8/ad_ac, `[sync-check]` 0 differed), so a `-Direct` digest FAIL with that shape is not the direct path |
| `-DirectCut <s>` | (implies `-Direct`) `NHL_DIRECT_CUT_AFTER=<s>`: the direct path dies that long into direct play; verdicts add each copy's `game traffic back through the tunnel`, and the match must reach its end with identical digests |
| `-Shootout` | (implies `-Versus`) Online Shootout instead (Play > Online > Online Shootout, Ranked Quick Match; on a game server since 2026-12-11 (it logs "play started" then, but peer hosted it would not): play is gated on both copies presenting gameplay, not Blaze); the end menu is left by Exit |
| `-HandsOn <n>` | a person plays Player`n` with a real controller (`NHL_DEV_PAD_REAL=1`, `NHL_INPUT_FOCUS=1` on every copy: the pad drives the window in front); the rig walks the menus, sends that copy no play moves |
| `-ChatCheck` | (implies `-ToEnd`; the relay lag kick off, `NHL_DEDICATED_LAGKICK=0`) text chat around the match: global room closed in play (`[chat] match on`), Player1's game line reaches Player2 in play; after the end both global rooms open again (`[chat] match over`), a post-game line goes each way, Player2 presses A until `[chat] no game: chat off`, then Player1's line must not reach it. Shots `p<N>_win_chat_*.png` |
| `-Tunnel` | peer traffic, voice, invites through the match server's game tunnel (`online_test.ps1 -Tunnel`) |
| `-Slots` / `-SwitchAt <s>` | blue/green: redirector + Blaze slot a (+ api and tunnel match-server processes). `-SwitchAt` runs a stand-in game (`tools/tests/test_slot_client.cs`) on slot a, starts slot b during load, switches the redirector at `<s>` into play and drains slot a (as `tools/deploy/blaze_deploy.sh`); both players leave from the pause menu, P1 tries a new session on slot a (refused), the stand-in leaves, slot a must exit 0, a fresh Player3 (booted at the switch, held at the title) signs in to slot b. Sets `NHL_UPDATE_POLL_S=5`. Window captures `shots\p<N>_win_*.png` |
| `-ToEnd` | play until both game reports are in (`submitGameReport` x2 in `blaze.log`), at most `-Seconds`; use with `-PeriodMinutes 1`; release check 10-30 min |
| `-PostGame <n>` | with `-ToEnd`: after the end, `n` rounds of `shot p<N>_post_<i>` then `A`, 4 s apart, on both copies (post-game screens, e.g. a level up) |
| `-Database <conn>` | PostgreSQL for Blaze (`online_test.ps1 -Database`): EASHL stats, pro levels, clubs. Needs `NHL_LOG_ASSET_OPENS=1` in the environment like every gated run; test accounts already in a club take the club hub instead |
| `-ClassicMenu` | game files with the pre-revamp menus (#95): lobby is Community > Lobby |
| `-InviteKeyCheck` | (implies `-Tunnel`) Player1 taps LS in main menu, room, side select, loading; `[online] invite friends` must appear in the log at side select only. One verdict per screen, shots `p_inv_*.png` |
| `-JoinerInvite` | (implies `-Tunnel`) Player2/Player3 made friends through the match server; Player2 invites Player3 from side select (LS, A); Player3 accepts and must reach the same side select. Ends there |

Verdicts written to `summary.txt` (only the checks that apply to the chosen mode):
- always: `run completed`.
- `-InviteKeyCheck`: `invite list on the left stick at <screen>`.
- `-JoinerInvite`: `the joiner (Player2) invites Player3 from side select`, `Player3 joins the session from the joiner's invite`.
- `-ToEnd` or `-SwitchAt`, only when p1 and p2 both wrote a probe digest (`NHL_PROBE=1` in `-Env`; without it these two
  verdicts are simply missing): `digests p1/p2 identical from kickoff (digest_p1_p2.txt)` (from `tools/analysis/digest_compare.py`:
  identical on every tick, or its `differing ticks from kickoff: 0` line, which counts every tick, also in a run that
  began before kickoff or past the 40 runs it prints)
  and `[sync-check] ran, nothing differed or out of step` (the last `[sync-check] N records ... M differed` line of each copy,
  plus any `[sync-check] record ... out of step` line).
- `-SwitchAt`: `switch mid-match (slot b up, redirect, slot a draining)`, `Player<N> scorebug notice` (x2),
  `both left the match, Blaze ended game N` (not with `-ToEnd`), `Player1 refused a new session on draining slot a`,
  `Player1's refusal popup: version out of sync` (a `[stdPopup] showBasic` line), `slot a exited 0 once the stand-in left`,
  `fresh Player3 signed in to slot b only`.
- Observer / watch runs print the three digest comparisons as `Say` lines (no verdict); without all three digests it
  says to run with `-Env NHL_PROBE=1`.

Gotchas: a profile that has never run gets the first-run prompts; copies write to their own logs, which the script
deletes at start (the game appends, an old log would fool `Draws` and the "mark done" wait). `documentation/workflows/test-speed.md` lists a known
Versus problem (player 2 often gets "This game session is no longer available", cause unknown there).
Typical durations (from `documentation/workflows/test-speed.md`): 60 s play match ~229-239 s, 180 s play ~343 s.

## 4. `tools/e2e/online_test.ps1` - the local server stack

One-command same-PC online setup: fresh match server (`py online\matchserver\matchserver.py --db out\online-test\matchserver.db
--host 127.0.0.1 --server-key online-test-key`, API `http://127.0.0.1:8470`), the Blaze server
(`online\blazeserver\bin\Debug\net8.0\blazeserver.exe`, config written as `zamboni-config.yml` in its work dir,
`ZamboniTopology: PeerHosted`, `MatchServerUrl`, `MatchServerKey`), then the game copies via `online_local.ps1 -DevPad`.
Needs Python 3 (`py`), the dev build, and the Blaze server built with the .NET 8 SDK (`online\blazeserver\README.md`).

| Param | Meaning |
|---|---|
| `-Role1/-Role2 dev|donator`, `-Rating1/-Rating2` | gamertag role and starting Elo (seeded straight into the SQLite db; a rated player gets `ranked_games = MAX(.., 5)`, i.e. placed) |
| `-Count 1..12` | game copies Player1..PlayerN |
| `-Database <conn>` | PostgreSQL connection for Blaze (EASHL clubs, HUT) |
| `-Server <ipv4>` | address the games reach Blaze at (a test proxy); also sets `ListenIp` |
| `-Tunnel` | tickets from `/api/game-ticket`; copies get `NHL_ONLINE_TUNNEL=127.0.0.1:47801` + `NHL_ONLINE_TICKET` |
| `-Otp` | also run the dedicated game servers (`StartLocalGameServerProvider: true`, provider ports 3737, ping site 17502) |
| `-VersusRelay` | with `-Otp`: `VersusOnGameServer: true` (now also the server default: every online mode plays on the relay; copies repeat by default) |
| `-GameRoot`, `-Exe` | game files / program |
| `-Updates <dir> -Release <ver>` | match server reads `<dir>\manifest.json`; tickets claim `<ver>`, `platform windows` |
| `-GmcTemplate <file>` | GM Connected league template (`tools/content/gmc_template.py`; default `out\gmc-template.json.gz` when present, then `--gmc-template ... --league-port 80`, else GM Connected is off) |
| `-BlazeApi` | Blaze gets `ObserverKey: online-test-key` (its keyed HTTP API on 8082, `/nhl14/...`; observers on) and the match server `--blaze-api http://127.0.0.1:8082/nhl14` with `RINKSIDE_OBSERVER_KEY`: watcher lists and the lobby player card's `/api/players/<name>/otp` |
| `-Keep` | keep the previous match-server database |
| `-Stop` | stop servers and games of a previous run (pids in `out\online-test\pids.txt`, plus `nhllegacy` under the repo) |
| `-Slots` | blue/green layout: redirector-only Blaze (port 42124, `RedirectTargetFile` = `out\online-test\active-slot`), slot a (`out\online-test\blaze`, core 16767, api 8082, callback 3939, provider 3737, relays 17600-17650, drain file `blaze\drain`), match server as `--role api` plus a `--role tunnel` process (`--tunnel-url http://127.0.0.1:47802`) |
| `-StartSlot b` | only start slot b (`out\online-test\blaze-b`, core 16768, api 8083, callback 3941, provider 3738, relays 17650-17700) beside a running `-Slots` rig |
| `$env:RINKSIDE_OBSERVER_ALIAS=1` | Blaze `ObserverAliasSlot: true` (observers get index 12 so a full 12-player lobby can be watched) |
| `$env:RINKSIDE_VERSUS_PEER=1` | Blaze `VersusOnGameServer: false` (set by `otp_match.ps1 -PeerTunnel`) |
| `$env:RINKSIDE_PEER_FAR_MS=<n>` | Blaze `PeerFarMs: <n>` (`otp_match.ps1 -Direct` sets 0: peer hosted whenever the direct probe answers); this or `RINKSIDE_TEST_PING_MS` also writes `PeerOnlyOutsideNorthAmerica: false`, as every copy's address is loopback, of no region |
| `$env:RINKSIDE_TEST_PING_MS=<n>` | Blaze `TestPingMs: <n>` (Rust): the ping `createGame` takes the host to have, 60 or more makes a two-player lobby peer hosted |

The slot port table in the script mirrors `online/blazeserver/Slots.cs`. After start it prints each player's rank,
rating, role and tag colour. Logs: `out\online-test\matchserver.log`, `out\online-test\blaze\blaze.log`
(and `blaze.err.log`).

## 5. `tools/e2e/online_local.ps1` and `tools/e2e/netplay_local.ps1`

`online_local.ps1`: launch 1-4 copies in the game's own EA online mode (`NHL_ONLINE`, `online/client/network/online.h`). Params:
`-GameRoot` (required), `-Exe`, `-Count`, `-Server` (default 127.0.0.1), `-Trace 0|1|2` (`NHL_ONLINE_TRACE`, 2 = per-packet),
`-Tunnel host:port`, `-Tickets t1,t2`, `-Accounts t1,t2`, `-Only <N>` (start only copy N), `-Pad <dir>` (copy N reads
`<dir>\pN.txt` as `NHL_DEV_PAD`), `-DevPad` (copy N reads `out\online-local\p<N>\pad.txt`). Removes `NHL_NETPLAY`
from the environment. Logs `out\online-local\p<N>\nhllegacy_p<N>.log`.

`netplay_local.ps1`: the older host/guest lockstep rig over 127.0.0.1 (`NHL_NETPLAY=host` / `join:127.0.0.1`,
`online/client/netplay/netplay.cpp`), dirs `out\netplay-local\{host,guest}`, logs `nhllegacy_{host,guest}.log`; watch for
`[netplay] DESYNC` / `in sync`. Params map 1:1 to env: `-Port` -> `NHL_NETPLAY_PORT` (47700), `-Delay` ->
`NHL_NETPLAY_DELAY` (3), `-HashEvery` -> `NHL_NETPLAY_HASH_EVERY` (60), `-Dump` -> `NHL_NETPLAY_DUMP`, `-Raw`
-> `NHL_NETPLAY_RAW` (hex ranges), `-Clock quantized|strict|loose|off` -> `NHL_NETPLAY_CLOCK`, `-Fps` ->
`NHL_NETPLAY_FPS` (30), `-Record/-Replay` -> `NHL_NETPLAY_RECORD` / `NHL_NETPLAY_PAD=replay:<file>` (the guest always
gets `NHL_NETPLAY_PAD=none`), `-PollLog` -> `NHL_NETPLAY_POLL_LOG`, `-ShotEvery` -> `NHL_NETPLAY_SHOT_EVERY`,
`-HashFrom/-HashTo` -> `NHL_NETPLAY_HASH_FROM/TO`. The script's own header names itself `_netplay_local.ps1`; the file is
`netplay_local.ps1`. Whether this old lockstep mode is still used by the shipping game is (unknown); the
current online play is server-hosted (see [../game/simulation-and-netplay.md](../game/simulation-and-netplay.md)).

## 6. Scenario rigs built on the same stack

`three_humans.ps1`, `four_on_a_side.ps1` and `period_for_skaters.ps1` take `-Out <dir>`, `-GameRoot`, `-Exe`, `-Lock`, `-Budget`,
call `online_test.ps1 -Otp -Count N` (3, 4, 2), drive pads with `shared/diagnostics/dev_pad.cpp`, and write `summary.txt` with PASS/FAIL per
check (the `Say`/`Verdict` pattern). The other rows are single-copy or offline scripts with their own parameters (listed per row).

| Rig | What it proves | Verdicts |
|---|---|---|
| `three_humans.ps1` (`-Format 5|3`, `-Budget 420`, `-Light 1`, `-PlaySeconds 45`, `-PlayerRoom`, `-RoomPassword`, `-ClubRulesOff`, `-Private`, `-InviteInRoom`, `-RoomProbe`, `-MatchCount`, `-P1RD`, `-P3Left`) | Three humans in one Team Play session (2 v 1): P1 creates (OTP Club Rules on), P2/P3 join; P1's cursor walks RW > LD past P2 at LW (no player in two rows: side select row trace via `NHL_APT_TRACE`), both captains ready; every copy must stay up, Blaze must log "All players are done loading", play must start. Regression for 0.25.0 crashing a copy every time (call to 0 / heap faults). `-Format 3` sets `NHL_TEST_SKATERS=3`. Every copy runs `NHL_PROBE=1`; P2/P3 must match P1 tick for tick from kickoff (`digest_p1_p*.txt`). First-faceoff lineups must match readied positions (`online/client/lobby/lobby_positions.cpp`). `-PlayerRoom` makes the session in a player room (P1: Create Room "aaa" typed on the game's keyboard, A x3 + START; `-RoomPassword` locks it with "aaa", which P2/P3 type to join). `-ClubRulesOff` turns OTP Club Rules off: sides at side select, positions on Position Lock (Any first; no A before it, or players ready at Any). `-Picks "a,b,c"` (with `-ClubRulesOff`) sets P1-P3's Position Lock rows (Any 0, C 1 ... G 6; default `5,3,1` = LD, LW, C); every copy must also hold the same lineup (same human in the same entry of each team). With `-ClubRulesOff` every human who picked a position must play it on whatever line is out (`online/client/match/team_play_lines.cpp` `FollowLines`): from `NHL_3V3_TRACE=1` `[lines] ice:` / `[lines] follow:` / `[lines] controlled:` lines, the hold moves at least once, the held player is in every full-strength snapshot but at most 2 in a row (a change on the fly), each player the hold moves to gets the human's controller, also in live play (`NHL_TEST_LINE_CHANGE=1200`: each held human's player reaches the bench in a change on the fly, which idle pads never make), every copy moves the same holds, nobody is on twice, and some team with a human must go through three skater groups. Club Rules is set on the create screen by the screen's own trace (`highlightRow` and the `CLBRULE` value), not by counted presses: the screen keeps the last session's settings and RIGHT cycles the value. The rig sets `NHL_FULLSCREEN_MENU=1` (the RinkSide menu, whose session grid it drives, is opt-in in `nhl_enhancements.ini`). Idle pads make no icing or offside, so the rig calls delayed test minors on roster 12 (`NHL_3V3_TEST_DELAYED`, `NHL_3V3_TEST_PENALTIES=010101`, `NHL_3V3_TEST_ROSTER=12`); the first is boxed at the 1st period's end, so use `-PlaySeconds 480 -Budget 1200`. `-Sides "L,L,R"` sets their sides (L or R). `-P1RD` (Club Rules on): Player1's walk stops at RD (walk `1 3`), held to 13; without it the walk is RW > RD > LD (`1 3 4`: 3 on 3 offers either D). `-P3Left` (Club Rules on): Player3 readies at C on the left side with Players 1 and 2 (3 humans v a CPU team; no right captain). `-P3Goalie` (Club Rules on): Player3 readies at G and must be held to 18 (with `NHL_TEST_GOALIE_LOOKUP=0` in the environment it tests the goalie correction). `-P3Idle <s>`: Player3 moves to his row but never readies and the side select countdown is `<s>` seconds (`RINKSIDE_TEST_READY_COUNTDOWN`, which `online_test.ps1` writes as Blaze `Config` `OSDK_OTP_READY_COUNTDOWN_TIMER`); an unreadied player is left out of the match. A fresh profile is pressed through the game's first-run screens (Select Experience) before sign-in. `-Private` makes a Private Session and P1 invites P2/P3 from side select (`-Tunnel`, friends via the API; `-InviteInRoom`: they accept in the room). `-RoomProbe "Y,DOWN,..."` screenshots each press on the room list and stops. `-Forfeit yes|no|solo|pause` (Rust servers: `$env:RINKSIDE_SERVERS="rust"`): 15 s into play a forfeit vote (`online/client/match/forfeit.h`, `NHL_FORFEIT_TEST=1` skips the period and score checks, `NHL_FORFEIT_AUTO` answers for Player2): `yes`/`no` Player1 types `/forfeit`, `solo` Player3 (alone on his side) does, `pause` Player1 goes START, DOWN to Forfeit, A, UP to Yes, A (shots `out\online-local\p1\ff_1..5_*.png`); the pause item and confirm need `RS_FORFEIT` / `RS_FORFEIT_CONFIRM` in the game folder's text databases (a roster pack built from this tree; `out\rel-game` was given them by hand). `-MatchCount` is not usable yet (START opens no pause menu in these matches) | `the session is 3 on 3` (3v3), `Player1's walk RW > LD (...)`, `no player in two rows of Player1's side select`, `every copy up`, `All players are done loading`, `play started`, `every copy has the same lineup`, `Player<N>'s lineup (held to: ...)`, `Player<N> (team T, first held R) follows his position to the line out`, `Player<N> plays each player he follows to`, `the lines changed during play`, `every copy moved the same holds`, `a human changing on the fly plays the player coming on at once`, `every moved hold took its human's controller` (`-ClubRulesOff`), `Player1 and Player<N> identical from kickoff`, with `-Forfeit`: `Blaze knows Player<N>'s forfeit side`, `Blaze: Player1 started a vote with 2 voters`, `Player3 never saw the vote`, `Blaze: the side forfeited`, `Player<N>'s copy: lost/won`, `Player<N>'s match ended` (or for `no`: `Blaze: the vote failed on a no`, `the match went on`), `Player1 confirmed Forfeit in the pause menu` (`pause`); `every copy wrote probe digests`, `run completed`; a fatal log line is appended as `Player<N> <line>` |
| `versus_afk_queue.ps1` (`-Out` required, `-Exe`, `-GameRoot`, `-Away 1` or `2`, `-Probe "a,b,..."`, `-LeavePresses`, `-Budget 600`) | Ranked Versus with a player away from the controller (`ServerGame.NoteTeamSelectSplit`): `online_test.ps1 -Count 3` (peer-hosted Versus as on prod); Play > Online > Online Versus Play, the `-Away` player searches and then presses nothing, the other is matched with it and backs out of Select Teams (B, Yes), then Player3 searches, then the leaver dismisses "Your opponent has left the match." and searches again. Blaze makes Player1 the host on this rig, so `-Away 1` is the away host (its lobby must not be filled) and `-Away 2` the away guest (its game shows the OK box and must not search by itself; the rig then presses OK and Search at once, as prod's quick re-search, which must be refused: shot `p2_p_03c_refused_popup.png` shows "No opponents found..."). Menu presses are held (`A 150`) with pauses; a lost pad write is retried. `-Probe` shoots each press from the main menu for Player1 and stops | `Player<N> is the one left behind`, `Player<N>'s game does not search by itself` and `Player<N>'s search right after the split refused` (guest only), `Player3 not matched with the away Player<N>`, `Player<N> not searching again`, `Player<leaver> and Player3 matched`, `Player<N> still not searching (end)`; `RESULT PASS` |
| `three_on_three_penalties.ps1` (`-Penalties 1010110`, `-PenaltySeconds 3000`, `-Roster`, `-PlaySeconds 2100`, `-Budget 2700`, `-Delayed`, `-Gap 900`, `-Private`, `-P1RD`, `-P3Left`) | EASHL 3 on 3 penalties from beginning to end on `three_humans.ps1 -Format 3` (P1 LD + P2 LW v P3 C, CPUs elsewhere): a minor at each stoppage on the listed teams (`NHL_3V3_TEST_PENALTIES`), long enough to overlap (`NHL_3V3_TEST_SECONDS`), so the default plays 3 on 2, 2 on 2 (the power-play team's penalty), 2 on 1, 1 on 1, 1 on 0, a stacked penalty, then every release. `-Penalties` items `<team>:<n>` box roster skater `n` (home: P1 LD 12 / RD 13, P2 LW 0, C 1; away: P3 C 1, CPUs LD 12 and a wing) and `g<team>` is a power-play goal by that team (releases the other team's shortest penalty), e.g. `"1:1 0:12 g0 0:0 1:12 0:1 g1"` with `-Delayed`. `-Delayed` calls them in live play (`NHL_3V3_TEST_DELAYED`, at most one every `-Gap` box-clock ticks): delayed penalties boxed at their whistles, as in a match. `tools/analysis/penalty_check.py` reads every copy's `NHL_3V3_TRACE` lines into `penalties.txt` | `three_humans.ps1`'s, then `penalties (penalties.txt)`: one skater off per penalty and back per release, full strength and nobody boxed on the ice at every puck drop, a released skater on the ice within 3 s, nobody short in live play for over 3 s, the same penalties on every copy; at every faceoff (`[faceoff-state] kind=team`) each team lines up its strength with nobody from the box, someone at C, every skater within 16 m of the dot, and every unboxed human (`--humans`) |
| `four_on_a_side.ps1` (`-Format 3`) | Four humans on one side of a 3 on 3 session: P2 at C, P3 at LW, P4 at LD, then P1 must get onto the side and ready at G. Regression for the side select's `GetNextFreePositionIdx` 3-on-3 rule (`tools/content/ui_patch.py` `SIDE_SELECT_FREE_ROW_HEAD`). Shots `03`/`04` show crossed-out rows | `Player2 ready at C`, `Player3 ready at LW`, `Player4 ready at LD`, `Player1 (4th on the side) ready at G`, `run completed` |
| `period_for_skaters.ps1` (`-Budget 300`) | Create Game Session: Period Length follows Skaters by hand (`online/client/lobby/session_settings.cpp`): 3v3 -> 3 MIN, 5v5 -> 5 MIN, a hand-picked length stays; Blaze must receive `PeriodLength=5` and `Skaters=3`. Shots 01..05 | `Skaters 3 vs 3 by hand sets Period Length 3 MIN`, `Skaters 5 vs 5 ...`, `Skaters 3 vs 3 again ...`, `a Period Length picked by hand is left alone`, `the session Blaze gets is 3 on 3 with the period picked by hand (5)`, `run completed` |
| `gmc_advance.ps1` (`-Out` required, `-Exe`, `-GameRoot`, `-GmcTemplate`, `-Advances 3`, `-Period 3\|4\|5`, `-FromDb`, `-Watch`, `-Python`, `-Play 45`, `-Budget 1200`; on `rig\Rig.psm1`) | GM Connected with two copies (`online_test.ps1 -Tunnel`): new 32-team league (Pittsburgh), Player2 joins as Seattle, first advance, a line change, a trade, the commissioner's game killed 4 s into an advance, the two GMs' own game (a line of each team is changed between the two copies' readings) until Player2 quits, then `-Advances` more. ~9 min. `-Watch`: only the league and that game, which a player who is in no league spectates. With `-Period` only longer schedule periods: Player1 picks 4 weeks (3), half a season (4) or to the season's end (5) in Create a League and advances alone (`-Advances` after the first; every past game must have a result, the period must have the length picked); `-FromDb <gmconnected.db>` goes on with the league of an earlier run. Judged by the league service's database (`gmc_league.py state`/`check`), not by the picture. The hub's menu keeps its last entry and wraps around, so the rig keeps count of the marked entry | rosters whole after every step (no player on two teams, no line slot of a player who left), each club's spent payroll in step with the season's days (within 10%), line change kept, trade carried out once by the next advance, every record as before the crashed advance, equal `[match-teams]`, `[sync-check]` 0 differed, the day moved, no error in the service's log. `gmconnected.db` and `league-<step>.json` stay in `<Out>` to replay a failure from |
| `room_format_label.ps1` (`-Skaters 3|5`, `-Budget 300`) | A lobby room's format label (`tools/content/ui_patch.py` `ROOM`, Blaze `band` attribute): both copies go to the Team Play Lobby room, Player1 makes a session (Skaters by hand), Player2 stays in the room and screenshots its member list (`p2_00_room_before`, `p2_01..03_room`): the row of Player1 must show the controller and `3v3` / `5v5` beside it (visible check) | `the session Blaze gets is 3 on 3` (or 5 on 5), `Player2's room screenshots written`, `run completed` |
| `otp_card.ps1` (`-PgBin <bin>`, `-ServerOnly`, `-Budget 420`) | The online player card's Team Play line: a throwaway PostgreSQL cluster in `<Out>\pg` (port 55433), `online_test.ps1 -BlazeApi -Database`, both copies signed in; Player1 gets seeded team games as the servers store real ones: five unranked that count (three Club Rules on: `gameType5` + `eashl_games`; two off: `gameType3`; skater W, L, overtime loss, goalie W, goalie overtime loss, 7 points) and two that must not (one nobody finished, gendphase 1; one Player1 quit). The match server must answer `5 GP 2-1-2 7 PTS` for Player1, `0 GP 0-0-0 0 PTS` for Player2 and 404 for an unknown name, and the player level (rows carry `created_at`: one counted game is before `EashlLevelSince` and gives no XP; a grade over 100 counts 100): `LVL 3 235/440 1055 XP` and `LVL 1 0/400 0 XP`; then both go to the Team Play Lobby and screenshot the card (`p1_room`, `p2_room`: PTS / record / LVL, visible check), attribute 25 must be the level. `-ServerOnly`: the server checks without the game (known_users rows stand in for sign-ins), under a minute | `match server answers PlayerN's line ...`, `... level ...`, `an unknown player is a 404`, `PlayerN's card LVL (attribute 25) is N`, `PlayerN's copy fetched its line ...`, `PlayerN's card read attributes 21-25 from it`, `PlayerN's game relabelled the card`, `room screenshots written`, `run completed` |
| `club_3v3.ps1` (`-Out`, `-GameRoot` required, `-PgBin <bin>`, `-Format 3\|5`, `-Lineup`, `-Practice 1\|2`, `-ToEnd`, `-Servers rust\|csharp`, `-PlaySeconds 45`, `-Hold <s>`, `-Budget 480`; exits 1) | EASHL club matches, 5 on 5 or 3 on 3 (~3 min each): its own light game folder `out\club-game` with the club menus patched in a real `_mods`, a throwaway PostgreSQL cluster (port 55434), two copies that each own a club. Both take centre in the dressing room, pick the format in Room Captain's Options and search; with `-Format 3` a 3 vs 3 and a 5 vs 5 search first run side by side for 10 s and must not pair. Then side select, the match and 45 s of play; with `-ToEnd` to the end (`NHL_TEST_EVENTS`), and both clubs' record and Online Season must count it. `-Lineup`: both in one club; RW + LW must be stopped before Blaze, RW + LD must search. `-Practice 1` or `2`: that many players of one club go from the hub to its practice room, Start Practice, a side each, and must still be on the ice and in step after `-PlaySeconds` (~2.5 min). Needs `out\online-local\p1`, `p2` profiles past the first-run screens. The new texts (`TXT_CLUBS_*`) are blank without a text database made by `roster_default.py` | `a 3 vs 3 club and a 5 vs 5 club are not paired`, `Blaze made a N vs N club game`, `PlayerN's match has N skaters a side`, `... is in the arena`, `... stayed in step`, `the copies' states were compared and none differed`, `both copies built the same teams`, `nobody out of step at the relay`, `run completed`; `-Lineup`: `the captain's 3 vs 3 reaches the other member's copy`, `RW and LW: the 3 vs 3 search is stopped`, `RW and LD: the 3 vs 3 search starts` (`result.json`, screenshots) |
| `ps_button_icons.ps1` (`-GameRoot`, `-Dir` required, `-Exe` default the dev build, `-Lock`, `-TimeoutSec 150`; exits 1) | PlayStation button icons (`shared/input/ps_buttons.cpp`): three boots on one user folder to the first menu (A at the language picker, START from the legal screen), each shooting the menu and the Help popup (BACK): `NHL_BUTTON_ICONS=playstation`, `=xbox`, then unset (the connected controller decides). Dumps the redrawn icon files (`NHL_PS_BUTTONS_DUMP`) and draws `ps-icons.png`, each beside the game's own (`tools/content/ps_button_art.py --compare`) | `PlayStation launch reached the menu`, `... redrew the A button (cross)`, `... kept no icon it meant to redraw`, `Xbox launch reached the menu`, `Xbox launch redrew no icon`, `automatic launch looked for a PlayStation controller` |
| `language_test.ps1` (`-Right`, `-Lock`, `-TimeoutSec 150`; exits 1 on failure) | Boots twice on one user folder: launch 1 picks a language (RIGHT x`-Right`, then A), launch 2 must not show the picker and must load the same string table `fe\loc\nhl_<language>.db` (launch 1's must not be English unless `-Right 0`). Writes `run1.log`, `run2.log`, `run<n>-picker.png`, `run<n>-menu.png`; prints milestones via `tools/analysis/launch_time.py`. Final line `[language] PASS|FAIL: ...` | one combined PASS/FAIL line (no summary.txt) |
| `save_guard_test.ps1` (`-GameRoot`, `-Dir`, `-Exe`, `-OldExe <build without the fix>`, `-Lock`, `-TimeoutSec`; exits 1; ~2 min) | Saves after a PC crash, and the favourite-team picker (issue 529). A new profile goes through the first-run questions (LEFT three times in the picker: Winnipeg, Washington, Vegas); then copies of its user folder boot at once with the profile zeroed, cut in half, missing, zeroed under a name without a backup, with only its header zeroed, and intact, and must reach the main menu without the questions with the same profile. With `-OldExe` the zeroed one must show the picker | `[save-guard] PASS\|FAIL <case>: ...`; `<Dir>/<case>/game.log`, `end.png`, `picker_0..3.png` |
| `music_check.ps1` (`-Seconds 60`, `-Match`) | One offline copy to the main menu; records the game's mix with `NHL_MIX_DUMP` (`shared/diagnostics/audio_probe.cpp`) and checks the right music bank opened (`_mods\audio\music` bank if present), the menu has music (most 5 s windows above -45 dBFS); `-Match` adds an offline Play Now game and checks the loading loop bank and sound. Outputs `menu_music.wav`, `loading_loop.wav`, `match.wav` | `the copy stays up`, bank-opened, `the main menu has music`, loading-loop checks, `run completed` |
| `verified_badge_test.ps1` (`-Dir` required, `-GameRoot`, `-Verified User`, `-Plain Select`, `-Port 18471`, `-TimeoutSec 150`, `-SkipGame`; exits 1; its own `Check` helper writes `PASS|FAIL <what>`) | Verified badge (`online/client/lobby/lobby_pictures.h`): server half (fresh match server, two accounts, host CLI `--set-verified <name> on|off`, `/api/online` and `/api/players` flags), game half (fresh profile to first menu with `NHL_LOBBY_PICTURES_TEST` naming a verified and a plain label; screenshot). Outputs `server.txt`, `game.log`, `verified-menu.png`, `verified-window.png`, `summary.txt` | `CLI --set-verified ...`, `/api/online: ...`, `/api/players/... verified`, `game reached the main menu`, `menu screenshots written`, `menu drew the verified label` |
| `winter_rink_test.ps1` (`-GameRoot`, `-Shots 3`, `-Open`, `-SkipRuns` = only rebuild the image) | Before/after of the 3 on 3 outdoor rink ice (`documentation/online/eashl-3v3.md`): two 3v3 Play Now matches via `rink_shots.ps1`, first with `NHL_3V3_OUTDOOR_ICE=0`, second with it on; one side-by-side image `out\bench\winter-rink-test\before_after.png`. It counts the decals laid onto the ice per run and expects 0 before and 3 after (prints `[winter] FAIL: the fix was not on/off as expected` and exits 1 otherwise) | `[winter] FAIL:` line / image |
| `rink_shots.ps1` (`-GameRoot`, `-Tag rink`, `-ThreeOnThree`, `-Diag "step;step"`, `-Shots 4`, `-StepMs 5000`, `-Env`) | Screenshots from one CPU-vs-CPU Play Now match (runs `bench_playnow.ps1 -Classic -FpsCap 60`), contact sheet `out\bench\<Tag>\sheet.png`. `-Diag` steps the renderer's draw experiments via `NHL_VK_DIAG_FILE` (`shared/renderer/core/nhl_vk_backend.cpp`), one step per shot, so one match can bisect which draws paint something; `-ThreeOnThree` sets `NHL_3V3=1` | artifact only |
| `rink_observer.ps1` | NOT a test: an operator tool (documentation/online/spectating-design.md) that mints an observer per live relay game and runs a game copy that watches it with the rink feed on (`online/client/spectating/rink_feed.cpp` posts 2D positions to the match server). Params `-Game -MatchServer -BlazeApi -BlazeHost` (+ `-BindIps`, `-WorkDir`, `-PollSeconds 15`, `-GoneSeconds 120`, `-Hours 12`, `-Scale`); keys only from `RINKSIDE_OBSERVER_KEY` and `RINKSIDE_RINK_KEY`; `-BlazeApi` must be `https://` or a loopback address (production's Blaze API answers on loopback only: use an SSH tunnel, `ssh -N -L 8082:127.0.0.1:8082 <user>@<server>`). A copy that exits is retried after 5 min (not every poll); a copy's `game-<id>` user-data folder is removed when its game ends. Uses Blaze's internal mint and `NHL_OBSERVER=1`. Needs a GPU. See [../online/spectating.md](../online/spectating.md) | none |

## 7. Benchmarks and timing scripts

All run a build with a scripted pad and print summaries; none take the game-run lock.

| Script | Purpose and output |
|---|---|
| `jersey_pack_check.ps1` (`-Exe`, `-GameRoot`, `-Merged` required; `-TeamSteps`, `-Side`, `-Presses 20`, `-Pick N`, `-Tag`) | The jersey pack (`tools/content/jersey_pack.py`) in the game: light copy of the game root with the merge's files in `_mods` (never written through a junction; FAIL if the installed `_mods` changed), then `hometown_remix_check.ps1` on it. Writes `out\jerseys\<Tag>\report.txt` + shots | artifact only |
| `hometown_remix_check.ps1` (`-Exe`, `-GameRoot` required; `-Presses 15`, `-Step DOWN`, `-Pick N`, `-TeamSteps N`/`-TeamKey RIGHT` (pad side on Select Teams, after a 4 s settle; the pad starts in the middle, so the survey changes no jersey without it), `-Side` (comma list of keys on Select Jerseys), `-Tag`) | Hometown Remix jerseys in the game (`tools/content/hometown_remix.py`): fresh profile, light window, scripted pad to Play Now's Select Jerseys, a shot per home jersey (`jersey_NN.png`; d-pad DOWN changes the home jersey, the right stick does nothing there). With `-Pick N` it picks the jersey N steps on (Anaheim's remix: 5 on the 2026-12-07 roster) and shoots the match (`ice_NN.png`). Writes `out\hometown\<Tag>\`; `[hometown] FAILED:` + `99_stuck.png` on failure | artifact only |
| `mods_check.ps1` (`-Exe`, `-GameRoot` required; `-NoMods`, `-Offline`, `-PageShots 34`, `-SeattleSteps 10`, `-Probe`, `-Tag`) | Player mods (game/mods.md) on a light copy of the game root (junctions, hard links) with a test mod: mod files win over the splash, PRESS START and Utah; the TU1 Xenia crowd / team-order patches taken, an unknown code patch refused, a data patch written, an off `_` folder ignored; Seattle at home plays with the mod's crowd; online off with `NHL_ONLINE=1` (corner card in `00_window_card.png`); team-select shots per page show the order. `-NoMods -Offline` is the control (RinkSide's splash, built-in Utah, the generic crowd) | `out\mods-check\<Tag>\report.txt` PASS / FAIL + shots |
| `pwhl_check.ps1` (`-Exe`, `-GameRoot`, `-Saves` required; `-Seconds 240`, `-Rules 7`, `-Tag`) | PWHL expansion (game/pwhl.md): old saves (one folder of ROSTER / SEASON / DYNASTY / BEAPRO files) seeded in a fresh profile, a CPU-vs-CPU Play Now (`bench_playnow.ps1 -Classic -UserFiles`) with `NHL_PWHL_RULES`, a called minor then a shorthanded goal (`NHL_3V3_TEST_PENALTIES=0g0`), empty nets. Checks each save converted at boot to its new size, and the rule lines (`-Rules 0`: none, the control). Writes `out\pwhl\<Tag>\report.txt` | PASS / FAIL + artifacts |
| `bench_playnow.ps1` | CPU-vs-CPU Play Now benchmark. Params: `-GameRoot` (required), `-Exe`, `-Seconds` (20 fast path / 180 `-Classic`), `-FpsCap` (default -1 uncapped), `-Tag`, `-Env`, `-Cache`, `-Profile`, `-ExtraArgs`, `-Shots`, `-Classic`, `-FreshCache`, `-Seed`, `-Affinity <hex>` (limits the game to those logical processors once in play, a stand-in for a smaller CPU). Default fast path (`documentation/workflows/test-speed-bench.md`): state-gated steps, warm pipeline cache `out\bench\cache-warm`, measuring starts at the first live tick, every run plays the same match (`NHL_PROBE=1`, `NHL_DET_TICKCLOCK=1`, `NHL_DET_RNGSEED=<seed>`, `NHL_DEV_BENCHSEED=<seed>`, `NHL_DET_CAMGATE=1`). The fast path needs a profile (`-Profile`, default `out\bench\profile-template`; the script throws without one); a profile that has played Play Now once boots straight into that matchup on START. Writes `out\bench\<Tag>\` (log, `pad.txt`, `probe_digest_<pid>.csv`, shots `01..04_*.png`, `play_NN.png`, `99_stuck.png` on failure) and prints: fps summary (`tools/analysis/bench_fps.py --after-mark ingame`), sim CPU per live tick (`tools/analysis/bench_pair.py`), game CPU in cores, other processes' CPU, foreground vs background seconds (background seconds are throttled). Output prefix `[bench] FAILED:` on failure |
| `launch_time.ps1` | Boot, tap a button every 0.3 s until the main menu (A at the language picker, START from the legal screen), report game start -> title -> usable main menu from the log via `tools/analysis/launch_time.py`. Params `-GameRoot`, `-Dir` (holds `cache\`, `user\`), `-Exe`, `-Env`, `-Tag`, `-Fresh`, `-TimeoutSec 180`. Screens are found from `NHL_LOG_ASSET_OPENS` lines; menus draw ~60 per frame, main menu 85+ (`[nhl-vk-fps] draws/frame`) |
| `menu_bench.ps1` | Menu probe run (`NHL_MENU_PROBE=<file>`, `shared/diagnostics/menu_probe.cpp`): walks a fixed route, summarized by `tools/analysis/menu_bench.py`. Params `-GameRoot`, `-Dir`, `-Exe`, `-FpsCap` (144), `-Display 0|1|2` (written into the build's `nhl_enhancements.ini`), `-Runs 3`, `-Tag`, `-Profile`, `-Commands <file>`, `-Env`. Run folder `<Dir>\<tag>-<n>\`; shared cache `<Dir>\cache` |
| `menu_online_bench.ps1` | One copy signed in to fresh local servers walks Leaderboards (back) and Online Versus Play (back), twice per launch; each press is marked `mark open|back <name>`; summarized by `tools/analysis/menu_press_times.py` (press -> screen usable, needs `NHL_APT_TRACE=1` + `NHL_LOG_ASSET_OPENS=1`) and `tools/analysis/menu_times.py` (load bursts). Params `-GameRoot`, `-Dir`, `-Exe`, `-Blaze`, `-Runs 3`, `-Tag online`, `-FpsCap 144`, `-Commands`, `-Env`, `-AtWelcome` (send `-Commands` while the sign-in welcome screen is still up, no Continue press first: shots and input checks of that screen). The Blaze exe needs `DOTNET_ROOT` when .NET is only in `%USERPROFILE%\.dotnet`, and `python` must be the real interpreter (a `py` shim leaks the match server) |
| `shader_start_test.ps1` (`-Build`, `-GameRoot`, `-Out` required; exits 1) | The New engine makes its shaders ready at start: first launch, second launch, damaged files, three unfinished launches, a day later; hidden, under a minute; writes `<Out>/result.txt` |
| `present_probe.ps1` | Frames reaching the screen vs the game's swap counter: runs `bench_playnow.ps1` in its own process, records with PresentMon (`-PresentMon`, default `%USERPROFILE%\tools\presentmon\PresentMon-2.6.0-x64.exe`), samples GPU load, prints `tools/analysis/present_probe_summary.py`'s line (`[nhl-present]`, PresentMon, `[nhl-vk-fps]`, GPU %). Params `-GameRoot`, `-Tag` (both required), `-FpsCap -1`, `-Seconds 15`, `-Env`, `-ExtraArgs` |
| `logscan.ps1` / `test_logscan.ps1` | `LogMatch` helper (dot-sourced by `otp_match.ps1`, `three_humans.ps1`, `bench_playnow.ps1` ...) and its self-test: compares `LogMatch` with `Select-String` on a log grown in random chunks, handles half-written lines, locked logs, new shorter logs. Prints `ok`/`FAIL` per case and `all passed` |

Probe-based tools these rely on (probe switches in section 11): `tools/analysis/bench_fps.py` (fps from `[nhl-vk-fps]` / `[nhl-vk-hitch]`,
`--min-draws 1000` to count only on-ice seconds, `--after-mark`), `tools/analysis/bench_pair.py` (sim CPU per live-play A tick from digest CSV
column `a_us`/`live`; with several runs only ticks whose full state hash is identical in all runs count; `--vs` compares builds),
`tools/analysis/probe_ticks.py` (rolling `[probe] last 300 A ticks` lines between two dev-pad marks), `tools/analysis/digest_compare.py` (first
differing tick, columns, distance from kickoff, re-convergence; `--kickoff <index>`), `tools/analysis/launch_time.py`,
`tools/analysis/menu_bench.py`, `tools/analysis/menu_press_times.py`, `tools/analysis/menu_times.py`, `tools/analysis/present_probe_summary.py`,
`tools/analysis/desync_compare.py` (traces uploaded by `online/client/diagnostics/desync_trace.cpp` to `POST /api/desync`). See
[../tools/python-tools.md](../tools/python-tools.md).

## 8. The scripted controller: `shared/diagnostics/dev_pad.cpp`

Enabled by `NHL_DEV_PAD=<command file>`. A detached host thread polls the file every 50 ms; if it has lines they are
read, the file is truncated, and the lines run in order (so a driver can append while the game runs; the game empties the
file, so writers retry on IOException, as `Send` does in every rig). Pad 0 (the first controller) reads the scripted
state only (`GetState(user_index, ...)` is the hook point; other users and everything when the variable is unset pass through).
`NHL_DEV_PAD_REAL=1` merges the real controller back in (with `NHL_INPUT_FOCUS=1` only into the copy whose window is
in front). The observer copy defaults to merging real input (`NHL_DEV_PAD_REAL` default 1 in `observer_walk.cpp`).

One command per line:

| Command | Effect |
|---|---|
| `A B X Y START BACK GUIDE UP DOWN LEFT RIGHT LB RB LS RS [ms]` | tap the button (held 120 ms by default). `GUIDE` = 0x0400, the Xbox button that opens the F1 menu. Logs to `shared/diagnostics/menu_probe.cpp` (`press`/`release`) and `online/probe.cpp` `OnPress` |
| `LT [ms]`, `RT [ms]` | trigger fully pulled (255) for ms (default 120) |
| `LT on`, `LT off` (and `RT`, and any button: `LB on`) | pull and hold, let go: the menus' dropdown lists stay open only while their trigger or bumper is held |
| `LX|LY|RX|RY <v> [ms]` | stick axis held at v (-32768..32767) for ms (default 500) |
| `wait <ms>` | sleep (blocks the command thread, later lines wait) |
| `tick <n> [button [ticks]]` | wait until the match's A tick n has started (needs `NHL_DEV_BENCHSEED`; `nhl::dev::BenchATicks()`); with a button, hold it from A tick n for `ticks` A ticks (default 4), timed by the sim so the game sees the press on the same state in every run |
| `shot <name>` | write the presented guest image to `<name>.png` beside the command file (`Presenter::CaptureGuestOutput`, `tools/replay/src/image_dump.h` `WritePng`); logs `[dev-pad] shot <path>` |
| `mark <text>` | logs `[dev-pad] mark <text>` (and into the menu probe); rigs wait on marks (`Marked 1 "done"`), `tools/analysis/bench_fps.py --after-mark ingame`, `tools/analysis/probe_ticks.py` use them |
| `say <text>` | post a text-chat line as if typed (`online/client/social/chat.h` `nhl::chat::Post`) |
| `accept` / `decline` | answer the waiting game invite (`nhl::online::AnswerInvite`) |
| anything else | `[dev-pad] unknown command: <line>` warning |

Key symbols: `nhl::dev_pad::GetState`, `Worker`, `Run`, `ButtonBit`, `Shot`, struct `Scripted g_pad` (atomics for buttons, triggers,
sticks, a `packet` counter bumped on every change so the guest sees a new pad packet). While a pad is scripted,
`nhl::probe::OnPadSampled` and `nhl::menu_probe::PadSampled` are called each poll. Other writers of the command file:
`online/client/spectating/observer_walk.cpp` (the observer's menu walk; it sets `NHL_DEV_PAD` itself, default a file in `%TEMP%`),
`online/client/profile/name_tag_hooks.cpp` (with `NHL_NAME_TAG_SHOTS` and `NHL_DEV_PAD` it appends `shot` lines to the pad file).
Gotcha: only the scripted pad may press during a probe run (any pad's rising button counts as "consumed" in `online/probe.cpp`).

## 9. `tools/` smoke and isolated drivers

### Boot smoke test
- `tools/tests/smoke_boot.ps1 -Exe <path> [-BootWait 45] [-Tag smoke]`: launches an installed or built `nhllegacy.exe` with no
  arguments (exercises the exe-relative `game\` default), finds the top-level window of the process (visible, at least
  400 px wide, retried through the wait: `Process.MainWindowHandle` can name another of its windows), screenshots it
  with `PrintWindow` to `%TEMP%\<Tag>_boot.png`, kills the process. Exit 0 and `OK: window WxH, screenshot: ...`, or
  exit 1 with `FAIL: process exited during boot (code N)` / `FAIL: no main window after Ns`.
- `tools/tests/test_smoke_boot.ps1`: runs `smoke_boot.ps1` against a stand-in WinForms exe (a 800x600 window with a smaller
  visible window above it) to prove the script finds the large one; no game or network. Prints `smoke boot test passed`.
- `tools/re/drive.ps1` uses the dev build and `out/game`. Pass `-Exe` and `-Game` to override them.

### C# isolated test drivers (Blaze, relay, node link)
Pattern: `tools/test_<x>.ps1` locates the .NET 8 runtime (`dotnet --list-runtimes`) and `csc.exe` (default
`C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\Roslyn\csc.exe`, parameter `-Compiler`),
compiles the production source files it tests together with `tools/test_<x>.cs` into a temp dir (`/nologo /noconfig /nostdlib`,
references from the runtime folder, a `GlobalUsings.cs`, a hand-written `.runtimeconfig.json`), runs it with `dotnet`, and throws on a
non-zero exit. No NuGet, no test framework; each `.cs` has a `Check(bool, string)` that throws, and `Main` prints results.
Several need `online\blazeserver` built first (`dotnet build online/blazeserver/BlazeServer.csproj -c Debug`), whose
`bin\Debug\net8.0` they reference.

| Driver | Tests (production source compiled in or referenced) | Notes |
|---|---|---|
| `test_gm_security.ps1/.cs` (`PolicyTests`, `HelperTests`) | GameManager security policy: `online/blazeserver/BlazePolicy.cs`, `GameJoin.cs` | no network |
| `test_lag_profile.ps1/.cs` | `LagProfile` (test-only network trouble profiles, `NHL_DEDICATED_LAG`): `online/zamboni/ZamboniDedicated/LagProfile.cs` | drop patterns |
| `test_no_port_topology.ps1/.cs` | what Blaze tells clients when the relay provider has no free port; runs against the built Blaze with a loopback stand-in provider | needs internet (Blaze startup fetches its public address from checkip.amazonaws.com); the script prints `SKIPPED` when unreachable |
| `test_node_link.ps1/.cs` (`Auth`, `Keys`) | Blaze's side of "contract C": `NodeLink.cs`, `NodeLinkAuth.cs`, `ServerFailures.cs` (node link, void rule) | loopback only |
| `test_observer_relay.ps1/.cs` (`Vectors`, `Compare`, `LobbyAndLimits`, `DelayAndLive`, `Snapshots`) | relay observer behaviour (`documentation/archive/netcode-research/observer-spec.md` 5.4): `ZamboniDedicated` + `ZamboniSynth/SynthClient.cs` | relays on 127.0.0.1-5; needs NLog 6.2.0 in the NuGet cache |
| `test_observers.ps1/.cs` (`Tickets`, `GameWatchers`, `SharedKey`) | Blaze observers (spec 4.5) against the built Blaze | no db/network |
| `test_ranked_player_display.ps1/.cs` | `online/blazeserver/RankedPlayerDisplay.cs` lookups | run in CI (`windows-tools` job) |
| `test_relay_net.ps1/.cs` (`-Off`) | relay `LobbyFragmentGrouper`, `RttEstimator`, `PortPool` (lobby fragment grouping, port use) | `-Off` runs the lobby case as the relay forwards with `NHL_DEDICATED_LOBBY_GROUP` unset and must fail |
| `test_relay_telemetry.ps1/.cs` (`SinkBatchesAndDrops`, `TickLogRetention`, `RelayEndToEnd`) | whole `ZamboniDedicated` source tree: telemetry sink, tick-log retention, relay end to end | runs twice, second time with `NHL_DEDICATED_TICKCLOCK=1`; needs NLog 6.2.0 |
| `test_result_trust.ps1/.cs` | `ReportTrust` (who may report a game, club games' agreement) and `ResultQueue` (result posts retried with one Idempotency-Key, kept on disk while the match server is down): `ReportLines.cs`, `ReportTrust.cs`, `ResultQueue.cs` | |
| `test_slots.ps1/.cs` (`RedirectTargets`, `Outdated`, `Drain`, `Header`) | blue/green slots in `Slots.cs`: redirect target file, outdated list and refusals, drain steps/exit, slot header | no db/network/Program |
| `test_sync_vote.ps1/.cs` | `ZamboniDedicated/SyncVote.cs`: who is out of step, when a player is dropped (NLog and the packet class stubbed) | |
| `test_sync_departures.ps1/.cs` | Full relay over UDP: six clients start, three leave with a vote pending, three continue beyond its timeout; both tick clocks | `-Out` keeps compiled runner, transcripts and tick logs (default `out/sync-departures`) |
| `test_tick_clock.ps1/.cs` (`-Bench`, `-Clocks 50`, `-Seconds 20`, `-Loaders 4`) | `ZamboniDedicated/TickClock.cs`; `-Bench` (`tools/tests/bench_tick_clock.cs`) runs old and new clocks under load per GC setting (~3 min) | 30 Hz period |
| `test_managed_relay_smoke.ps1` (PowerShell only, no `.cs`) | `ZamboniDedicated --managed` on loopback: builds the relay (`dotnet build` Debug), checks its stdout events and exit codes for bad arguments, join/stop, stdin EOF and a taken UDP port | sets `NHL_DEDICATED_BIND=127.0.0.1` for the relay |
| `test_orchestrator_e2e.ps1/.cs` (`Run`, `RunLink`, `RunDrain`) | E2E of `rinkside-node` (Rust) with real managed `ZamboniDedicated` relays on loopback via ZProtocol, then over the node link against Blaze's `NodeLink.cs` (a crashed relay and a killed node void their games; no forfeit stands), a drain deploy with two nodes, and a tick log shipped to `online/matchserver/matchserver.py` | builds BlazeServer and `rinkside-node` itself; uses TCP 47737, 47740, 47741, 47870 and UDP 47600-47609 on 127.0.0.1; args to the .cs `<node exe> <relay exe> <scratch> <matchserver.py>` |
| `test_slot_processes.ps1` (+ `test_slot_client.cs`, `test_slot_matchserver.py`) | Blue/green slots end to end with processes: slot a, slot b and a redirector-only Blaze beside a stand-in match server (`test_slot_matchserver.py <port> <log> <outdated,...>` answers every Blaze call with 200 and logs path, `X-Blaze-Slot`, body; names OUTDATED in presence answers) and a stand-in game (`test_slot_client.cs`). Checks ports do not clash, redirect follows the target file, slots send `X-Blaze-Slot` and state in presence, outdated players and a draining slot refuse new games, slot a exits 0 after its last game while slot b keeps answering | ports 16767/16768, 8082/8083, 3737/3738, 3939/3941, 42124, 17600-17700, `-MatchPort 28090`; build Blaze Debug first; prints `ok`/`FAIL` per check |
| `test_versus_afk.ps1` (+ `test_versus_afk.cs`, `test_slot_matchserver.py`) | A Versus player away from the game is not matched again after a team select split: a peer-hosted Blaze beside the stand-in match server and stand-in players (`test_versus_afk.cs`). Three scenarios as seen on prod: the host leaves (the guest's quick search is refused, a new searcher is not matched with it, its next search is taken), the guest leaves (the away host's lobby is not filled), the host's link report drops the guest (its search is refused, a new searcher joins the host). `-Out <dir>` keeps `summary.txt` and `blaze.log` | ports 16790, 8091, 3951, `-MatchPort 28091`; build Blaze Debug first; prints `ok`/`FAIL` per check and `PASS` |

`tools/tests/test_slot_client.cs` is also the stand-in game `otp_match.ps1 -SwitchAt` and `tools/deploy/test/slots.sh` use.

### Relay harness (`online/rust/crates/relay-harness`)
`rinkside-relay-harness` judges a game relay binary from outside: it starts the C# `ZamboniDedicated.exe` or the Rust
`rinkside-relay.exe` (`--exe`) as a child process and talks to it only over UDP, the observer TCP port, the CLI and the
managed stdin/stdout lines, so one set of checks pins both. Its game client and wire codec are written from
`documentation/servers/zamboni.md`, not from either relay. Every relay it starts is killed when its check ends; all
traffic is on 127.0.0.x. Build: `cargo build --release -p rinkside-relay-harness -p rinkside-node` in `online/rust`
(the `node` check runs the real node beside the harness exe). The C# relay builds with the pinned deps beside the repo:
`dotnet build online/zamboni/ZamboniDedicated/ZamboniDedicated.csproj -c Release -o <dir>`.

- `conformance --exe <relay> [--only a,b] [--slow]`: 24 checks, about 85 s (`--slow` adds `deadlines`, 61 s). Report:
  `out/relay-harness/<csharp|rust>-conformance-<utc>/conformance.json` (every passed item per check, the failure), relay
  logs in `logs/`. Exit 1 if any failed. Checks: `managed-cli` (from `test_managed_relay_smoke.ps1`: exit codes 2/3/0,
  ready/join/stop/EOF/revoke/kick/error lines, self-stop), `standalone-cli` (positional errors, admission, log file),
  `framing` (seq 256 start, acks, bundles with 1- and 2-byte trailing sizes, gaps: one ResendRequest per 50 ms, go-back-N,
  old sequences ignored), `lobby-messages` (two senders' interleaved 4-fragment `osdk` messages reach a third player
  whole, each in its sender's order; a message ending on a full fragment closes by its size header, not the 500 ms
  stall limit; the Rust relay before 2026-12-19 failed it), `reliable` (keepalive Sync and its echo, resends, a 24-packet burst from the sequence asked,
  redundant copies), `rounds` (CombinedInputs layout, folds and consumed counts, Empty entries, three Empty rounds then a
  pause, a Guaranteed tail), `catch-up`, `head-to-head` (no rounds after a Versus leave; full relay refuses joins),
  `malformed` (about 230 bad datagrams from a stranger and a player: dropped, counted in NETSTATS, never dumped),
  `bad-inputs` (252 bytes and kind 9 forwarded; 253 bytes, kinds 0/5/16 and a 1100-input queue kick the sender),
  `sync-vote` (play start, drop after `NHL_DEDICATED_DESYNC_KICK_MS`, back in step, no majority, no quorum with two),
  `loss` (40 s of lost rounds: single losses near and far must not freeze the picture, a clean player gets each packet at
  most twice), `departures` (from `test_sync_departures.cs`), `vote-kick`, `token-vector`, `observer-stream`, `observer-limits`, `observer-full-lobby`,
  `observer-in-match` (from `test_observer_relay.cs`: refusals, TICK frames equal the tick log, late joiner, LIVE, lobby
  replay, cap, rate limit, one stream per token, revoke, LOBBY order), `checkpoints` (RSC1 refusals; agreement by
  ordinal and X within 1800, majority by take tick + archive, else the first vote once all voted or after 1000 ms; SNAP
  order), `ticklog` (name, key order of every line kind, flushed while running, end line at exit, retention, sampling),
  `telemetry` (a fake match server: path, key, content type, contract fields and order, events, no addresses; needs the
  test-only `NHL_DEDICATED_TELEMETRY_URL`), `node` (the real `rinkside-node` with a fake Blaze on the node link and a fake
  tick-log store: reserve, join, play, vote kick, destroy, MAC-checked tick log shipped whole, killed relay, killed node),
  `lagsim` (`NHL_DEDICATED_LAG` with three profiles: delay 60 + jitter 20 each way, 30% downlink loss, a delay that starts 1.5 s in;
  round trips and loss counted against the profile with a tolerance), `ctrlc` (a standalone relay in its own process
  group gets CTRL_BREAK on Windows, SIGINT elsewhere: exit 0, `Shutting down...`, `Server stopped`, Disconnect to the
  player, tick log `end` line),
  `observer-late-join` (a 30 s match watched from its first round and joined late twice: every round arrives, and the
  relay keeps only the newest 256 KB in memory),
  `deadlines` (30 s silent before the match, 60 s load deadline, 5 s stall in the match, 60 s never in the match).
- `--hosted` (conformance and bench): the matches run in `rinkside-relay --host` processes, as Blaze runs them on Linux.
  Bench sizes: `--hosts n`, `--players 2,6`, `--pump-ms n` (the harness wakes its players that often, one thread for
  many: 5,000 matches need `--pump-ms 8` and about 13 of this PC's cores for the harness alone).
- `bench --exe <relay> [--runs 3] [--seconds 20] [--matches 4] [--same-phase] [--baseline <json>]`: 4 concurrent
  matches of 2, 3 and 6 synthetic players (ZamboniSynth's input pattern), one managed relay process per match as the
  node runs them; samples every relay's CPU time, working set and private bytes every 100 ms, the machine's busy time
  (`others_cpu_pct_of_machine` is everyone else's load) and the harness's own CPU; reports packets/s, input-to-round
  latency, `inputs_missed_tick_pct`, tick interval p50/p99/max and jitter, startup (spawn to `ready`); median of the
  runs. Each player sends on its own 30 Hz clock, offset by a golden-ratio share of the tick and running one tick
  per 600 slow (33.389 ms, so its phase sweeps the whole tick every 20 s, as a real game's clock drifts against the
  relay's), so input-to-round includes an even share of waiting for the relay's next tick (about half a tick at p50)
  whatever the relay's start-up time. `inputs_missed_tick_pct` is phase-independent: the share of inputs that reached a player in a later round
  than the first one it got more than 2 ms after the input was sent (a relay that holds inputs past a tick they
  could make, or keeps a standing queue, shows here). `--same-phase` puts every player on one clock started with the
  matches, the schedule before 2026-11-28: its input-to-round then mostly measures where that clock falls against the
  relay's tick ([../servers/rust-linux.md](../servers/rust-linux.md), "Relay"). Raw runs and 100 ms samples (CSV) go to
  `out/relay-harness/<label>-bench-<utc>/`. Baselines: `crates/relay-harness/baselines/`
  (`csharp-2026-11-28-provisional.json` was taken while other agents built on the machine). Rerun it on a quiet machine:
  `rinkside-relay-harness bench --exe <ZamboniDedicated.exe> --baseline crates/relay-harness/baselines/csharp-<date>.json`.
- `machine`: the machine info both reports carry (CPU, cores, RAM, OS, .NET and rustc versions, git commit; no host or
  user names).

Not covered (and why): LagSim beyond delay, jitter, loss and start time (burst, hitch, every and length are not measured); NAT port changes beyond one stray
endpoint; the Blaze side of the node link (`test_node_link.cs`, Blaze code); `test_observers.cs` (Blaze's observer
tickets); timing equality with and without observers (too noisy on a shared machine).

### C++ standalone checks (no game)
Compiled with clang and run directly; production source is included or linked unchanged, logging stubbed.
- `tools/tests/test_chat_filter.cpp`: the chat word filter `online/client/social/chat_filter.cpp` (cases `{in, out}`: caught vs not caught). Build:
  `clang-cl /std:c++20 /utf-8 /EHsc /DNHL_CHAT_FILTER_TEST /I. tools\tests\test_chat_filter.cpp online\client\social\chat_filter.cpp`.
- `tools/tests/test_det_log2.ps1` + `.cpp` + `.py`: `online/client/netplay/det_log2.cpp` (shared deterministic log2). The C++ scans every positive
  normal float, writes the ambiguous inputs and samples (`x_bits det_bits crt_bits double_bits`); the Python checks them against a 40-digit decimal
  reference (`Decimal`, bound 2^-46). Param `-Compiler`.
- `tools/tests/test_favorite_schedule.ps1` + `.cpp` (`-Live`): `shared/frontend/favorite_schedule.cpp` (parser, worker, cache, HTTP; times, club ids such as
  `Club("TOR") == 27`); `-Live` also fetches for ANA, TOR, SEA, VGK, UTA. Needs `third_party/rexglue-sdk/thirdparty/tomlplusplus/vendor` (so not in CI).
- `tools/tests/test_modern_team_assets.ps1` + `.cpp` (`-GameRoot` required, `-BuildDir`): `shared/frontend/modern_team_assets.cpp` (`Find`, `PrepareAssets`); needs the built game's compiled PNG resource `modern_team_logos.rc.res`.
- `tools/tests/test_observer_feed.cpp`: observer TICK frame parser and per-slot input rules (`online/client/spectating/observer.h`) vs the spec's test vector.
  Build: `clang++ -std=c++20 -I. tools/tests/test_observer_feed.cpp -o test_observer_feed.exe`.
- `tools/tests/test_observer_pair.cpp`: Versus/HUT observer 2-player comm rules (`PairRules`, `online/client/spectating/observer_modes.h`) vs `versus_repeat.cpp` and the stock query.
- `tools/tests/test_trajectory_body.cpp`: `online/client/diagnostics/trajectory_body.h` `CopyBody` stops at the body's own size (build with `-UNDEBUG`, uses `assert`).

### Python tests in `tools/`
Run from `tools/` (`cd tools; python -B -m unittest <module>`) unless noted:
- `test_rig_report.py` (`rig_report.py`), `test_bench_pair.py` (`bench_pair.py`), `test_digest_compare.py` (`digest_compare.py`),
  `test_probe_ticks.py` (`probe_ticks.py`), `test_spectate_texts.py` (`spectate_texts.py` against a fake Puck Peak `loc.LocFile`),
  `test_art_pack.py` (`art_pack.py` on a made-up game folder). These need no game files; CI runs the first five.
- Need game files, run as scripts: `test_branding_assets.py --game-root <dir> --cache-root <cache root, not cache/guest>` (read-only checks of the generated branding overlays after one launch; helper `entries()` reads BIGF archives), `test_ranked_team_select.py` (executes the generated APT name-binding instructions with fixture users; imports `test_branding_assets.entries`), `test_ui_patch_community.py --game "<...>/NHL Legacy/game"` (menu patches of `ui_patch.py` on the game's own files, e.g. matchmaking order).

### `tools/analysis/rig_report.py`
`python tools/analysis/rig_report.py <folder of run folders>`: each subfolder is a scenario (no subfolders: the folder is one). Reads every `*.log` and
`synth.txt` under it. Game logs: `[sync-check] N records compared, M differed`, `... the game rewinds` (2 players), `[sync-vote] ... differ` (3+).
Relay logs (ZamboniDedicated `SyncVote`; ZamboniSynth writes `relay.log`): `Play started`, `DESYNC ... out of step with`, `DESYNC no majority`,
`LAGKICK` (shown, not judged); `synth.txt`: `match i: NOT STARTED` fails. Verdict: PASS when sync records were seen (or relay plays started)
and none of differed/rewinds/repeated_faceoffs/votes/desyncs/no_majority/not_started occurred; prints `PASS|FAIL <name>: <why> (records compared N, relay plays started N, lag kicks N)`
and `x/y scenarios passed`; exit 1 if any failed, 2 on bad usage. Used with the `ZamboniSynth` load rig (`online/zamboni/ZamboniSynth/README.md`).

The report also counts `repeated_faceoffs` per player log. Consecutive restores at increasing input
records must share the same nonzero take tick and identical placement hashes over all 41 trajectories.
The archive hashes may differ. This catches a rewind on a non-checker even without a relay log.
A clean non-checker log alone still lacks enough evidence to pass.

## 10. Match server, Rust, CI and container harnesses

### Match server tests (`online/matchserver/test_*.py`)
Stdlib `unittest`, localhost only. Run all: `python -m unittest discover -s online/matchserver -v` (CI job `matchserver`). Modules:
- `test_matchserver.py` (`MatchServerTest` ~55 tests, `FakeMainServer`, `MainServerSignInTest`): end-to-end tests of `matchserver.py` (accounts, results, ranks, tunnel, etc.; the file is 1793 lines - search by test name).
- `test_gmconnected.py` (`GmConnectedTest`, `MatchServerLeagueTest`, `ThirtyTwoTeamTest`, `EntryDraftTest`, `DraftOrderTest`, `NewPlayersTest`, `ServedRosterTest`, `ServedPlayerTest`, `StoreLockTest`, `MemoryTest`): `gmconnected.py` league service and its place in the match server.
- `test_slots.py` (imports `test_matchserver`): Blaze slots - presence per slot, watcher lists per slot, update notice, observers per slot, watching a draining slot.
- `test_spectate.py` (`spectate.py`: `Observers`/`RemoteSpectate`/`RinkFeed`, routes, `clean_batch`), `test_telemetry.py` (`telemetry.py` + endpoints), `test_ticklogs.py` (`ticklogs.py`, `POST /api/ticklog`), `test_split.py` (`--role tunnel` / `--role api`, `tunnelsplit.py`, loopback), `test_namefilter.py` (`namefilter.py` username rules: `name_problem`, `bad_word`).
See [../servers/matchserver.md](../servers/matchserver.md) for what each module under test does.

### Match server harness
`online/rust/crates/match-harness` (package and binary `rinkside-match-harness`): black-box conformance checks and a
benchmark for the match server, written for the Rust port (`crates/matchserver`, binary `rinkside-match`). It starts the
server under test as child processes with CLI flags only (127.0.0.1, free ports, a folder per server) and talks to it
over HTTP, the UDP tunnel and the split-role control HTTP; it never imports the implementation. Children join a job
object (Windows) or get `PR_SET_PDEATHSIG` (Linux), so none outlive the harness.

Build only this crate: `cargo build --release -p rinkside-match-harness` in `online/rust`.

- `conformance --impl python|rust [--exe PATH] [--out DIR] [--jobs N] [--only TEXT]`: every check (Rust default exe
  `online/rust/target/release/rinkside-match(.exe)`). Each check starts its own servers, `--jobs` (default 6) at a
  time; checks that wait out a TTL (presence 30 s, online 120 s, spectate 60 s, rink idle 90 s) overlap with the rest.
  Covers the Python suite translated to outside checks (each check lists the unittest ids it covers; tests that only
  check internals are listed "not black-box" with the reason), the route table, tunnel kinds 1-15, `--role api` +
  `--role tunnel`, GM Connected (custom rosters too, `checks/gmc_custom.rs`: it writes roster saves itself from
  test_gmc_roster.py's tables and also uploads `tools/content/data/player_gear.SYS-DATA`, a real one), the one-shot admin
  commands, and databases written by the other implementation.
  Mixed checks (Python tunnel with a Rust api and the reverse; one impl's database opened by the other) need both
  implementations and are skipped otherwise; `MATCH_HARNESS_OTHER=python` runs them Python-against-Python as a self-test
  of the checks. Writes `conformance.json` and `report.md` (failures, every check, and every Python test with the checks
  covering it or the reason it isn't black-box; **UNCOVERED** marks a gap). Exit 0 only when nothing failed.
  Servers use the hidden `--test-tuning` / `--discord-api-base` flags ([../servers/matchserver.md](../servers/matchserver.md),
  "Hidden test knobs") except where a check needs production timing. Stand-ins (Discord, Blaze's API, the main
  server, tunnel control) are small HTTP servers inside the harness.
- `bench --impl python|rust [--exe PATH] [--out DIR] [--quick] [--only WORKLOAD]...`: production settings (no knobs) on a seeded database
  (built once under `out/match-harness/seed/`, copied fresh for every run). Samples the server process every 100 ms
  (CPU user+kernel, working set/RSS, private bytes, peaks) and reports startup to the first 200, idle memory after
  10 s (both always run; `--only` keeps the workloads whose name contains one of the texts), and per workload (public reads, signed-in requests, server-key posts, register/login, tunnel DATA, voice
  fan-out, 200 rink SSE streams, 400 held spectate long-polls) the median of 3 runs: requests/s, p50/p95/p99, CPU
  seconds per 1000 requests, peak memory, the harness's own CPU and the CPU other processes used meanwhile (a busy
  machine makes a run noisy). Machine facts without host or user names. Writes `bench.json` and `report.md`.
  On Linux the server runs with production's `MALLOC_ARENA_MAX=2` (the `nhl-match` unit's), unless the harness's own
  environment sets `MALLOC_ARENA_MAX` (passed on as is; 96 is glibc's default on 12 cores); the report names the value.
  Workloads stay inside the server's own limits at production settings (chat posts spread over accounts, telemetry
  and rink viewers over forwarded addresses), and the client reads every answer until the server closes, so its
  ports don't pile up in TIME_WAIT. A workload with any failed request in any run is `"valid": false` in bench.json
  and **INVALID** in report.md, with no speed given.
- `compare A.json B.json`: a markdown table of every number in two bench reports with the ratio B/A.

Reports land in `out/match-harness/<conformance|bench>-<impl>-<unix time>/` unless `--out` is given (servers' logs under
`servers/`, removed after a clean conformance run). The Python baseline the port is judged against is committed in
`crates/match-harness/baselines/`.

### Blaze harness
`online/rust/crates/blaze-harness` (package and binary `rinkside-blaze-harness`; Windows, and Linux for every
command but `bench`, `baseline` and `--db`: see "The Rust harnesses on Linux" below): black-box checks and a
benchmark for the Blaze server, C# now and the Rust port later ([../servers/blaze-rust-port.md](../servers/blaze-rust-port.md)).
It starts `blazeserver.exe` as a child process in its own folder with a written `zamboni-config.yml`: its own loopback
address (127.0.0.30-229, so the fixed redirector port 42124 clashes with no other Blaze on the PC), free ports, the
database off (empty `DatabaseConnectionString`) unless `--db`, peer hosted, no game server provider, and a stand-in match server inside
the harness (records every call; answers presence with an `outdated` list and `/api/server/verify` from a table). The
child joins a job object, so it dies with the harness (Linux: the server and each node lead a process group of their
own, killed whole when the harness drops them, relays included, and get SIGKILL if the harness dies). It talks to Blaze only over the wire with a Blaze client built on
`crates/blaze-proto`, which decodes every reply and notification with the schema golden-gen wrote. No C# changes or test
switches in Blaze were needed. Kestrel and the ZProtocol callback listener still bind `0.0.0.0` (Windows may ask about
the firewall once per binary path); the relays Blaze and the harness's nodes start get `NHL_DEDICATED_BIND=127.0.0.1`,
so they stay on loopback and ask nothing.

Build only this crate: `cargo build --release -p rinkside-blaze-harness` in `online/rust`. Blaze: build
`online/blazeserver` (Release), then pass `--blaze <blazeserver.exe>` (or set `RINKSIDE_BLAZE`; default
`online/blazeserver/bin/{Release,Debug}/net8.0/blazeserver.exe`). The Rust port runs the same way:
`--blaze target/release/rinkside-blaze.exe` after `cargo build --release -p rinkside-blaze` (results so far:
[../servers/blaze-rust-port.md](../servers/blaze-rust-port.md) sections 6 to 9).

- `peer --match <rinkside-match> [--blaze EXE] [--out DIR]` (about a minute, no game copies): which matches are peer
  hosted, with a real match server and tunnel and scripted games that have accounts, tickets, tunnel sockets and pings of their own; each
  signs in from a loopback address that `IpRegionsFile` maps to a region. NA+NA, NA+EU both ways, EU+EU, EU+South America, unknown,
  direct slower, gone or not needed, HUT, a lobby, a lobby one player left, no game server, the rule off, the built-in and a missing table.
  `peer.json`, each server's log and config, `regions.txt`. Needs `rinkside-relay` beside the Blaze exe.
- `conformance [--blaze EXE] [--out DIR]` (about 200 s, 227 checks): server A (redirector, observer key, slot `a`, drain file,
  redirect target file) is checked for the redirect (no file, port, ip:port, bad file), routing errors
  (`ERR_COMPONENT_NOT_FOUND`, `ERR_COMMAND_NOT_FOUND`, an SDK stub), the game's sign-in (preAuth, xboxLogin with its
  notifications, postAuth, fetchClientConfig, userSettingsLoadAll, localizeStrings, updateNetworkInfo, ping,
  userSettingsLoad), names (empty gamertag, `@` names refused after the 10 s observer wait), lookups, the HTTP API
  (`/status`, the observer routes' 400/403/404), presence (key, slot header, statuses in menus / lobby / playing),
  a lobby game (create, join, protocol mismatch, unknown game, state change, telemetry), the rest of a lobby's life
  (a game list that lists a new lobby with its `band` label and drops it once it starts, the reply before
  `NotifyGameSetup` and the session's game list before the reply, setGameSettings refused from outside and told to the
  players, player attributes without a client's rank label, mesh CONNECTED, in-game chat to the other players with the
  400 ms flood limit and the echo flag, removePlayer of an unknown game, a host leaving a peer game, cancelMatchmaking
  with and without a search, a search as a queued user), the lobby rooms (the room list, the Team Play Lobby by
  category, a player's room with a password, members told of each other after the answer, the rooms in presence,
  room chat, a kick with a ban, an empty player room closing), playgroups (`lobby.rs`: a club's home group made
  and joined by its key, the join notifications after the answer and the dressing room's resend, attributes, who may
  set and kick, lookups, playgroup chat, a member's search bringing the group into the game, the Xbox session,
  closed groups, the leader leaving, a disconnect), a lobby room's game list (getUserSetGameListSubscription), the
  menus' small components (news, ticker, OSDK settings, seasonal play, tournaments, surveys, online pass, census,
  association lists, leagues), a report's telemetry event, stats and leaderboards (`eashl.rs`: key scopes, the EASHL
  stat groups and their per-connection position order, the leaderboard tree, the club, player and HUT boards' layouts,
  the Elo board from the stand-in's `/api/players`), matchmaking and away players
  (from `tools/tests/test_versus_afk.cs`: a host leaving team select, a dropped guest, the refused quick re-search), a forfeit
  posted after a Versus player drops in play, game calls without sign-in refused, outdated players refused and signed
  out, then drain (a waiting search ended, refusals, presence, exit code 0 once its games are over: from
  `tools/tests/test_slot_processes.ps1`; a stale drain file in the output folder is removed first).
  Server B checks `RequireVerifiedPlayers`, then runs two probes recorded as findings, not failures: a frame header
  claiming 256 MiB (C#: private bytes +256 MiB) and a request nesting 100,000 structs (C#: the process dies with a stack
  overflow). Then the game server checks (`gameservers.rs`, 55, also alone as `gameservers`): server C runs the
  provider in its process (StartLocalGameServerProvider, ZamboniTopology Relayed, a `game-server-provider-config.yml`
  with a free relay port range), server D the node link with a real `rinkside-node` (and `rinkside-relay`, both found
  beside the harness binary, so build them too); on each a relayed game (its relay in the game data, UDP forwarded
  between two players, a third refused, the relay stopping), a dedicated Team Play game (its data, vote kick),
  observers (mint, relay hello over TCP, '@' sign-in, the mid-match replay, RSWCH, `/observers`, leaving) and in-game
  spectating (RSLIVE, `/spectatable`); D also refuses a node with a wrong key and fails a game whose node is killed.
  Writes `conformance.json`; exit 0 only when every check passed. Not covered (need more than this setup):
  room host transfer and attributes. Give `--out` as an absolute path: the servers' config files name paths inside it,
  and a relative one is read from each server's own folder (the drain, redirect and node link checks then fail). Two more servers with a one-port relay
  range check the in-process provider's `port_alert` telemetry (Blaze's telemetry on; off, with the provider's own
  MatchServerUrl: `Provider.Key: value` settings lines go to its `game-server-provider-config.yml`).
  Last the result path (`resultchecks.rs`, 20, also alone as `results`, about 75 s): log pruning (slot `lp`: 20 dated
  files planted in `logs/` beside the binary, the 13 newest left on a new day, 12 and today's on a restart; the
  planted files are removed again), the result queue folder (a server whose match server is a closed port queues a
  result in `ResultQueuePath`, is stopped; a second one on the folder posts it with the same Idempotency-Key, removes
  the file, sets an incomplete file aside as `.bad` and is not stopped by a broken one), and eight Versus scenarios
  in parallel: the 30 s grace (no other report: the result from the opponent's copy, a late report counts nothing;
  the other report within it; an early report while the other player is in play), a player's own QUIT starting their
  forfeit, a report during a forfeit's wait (posted as no forfeit), both reports before a leave (no forfeit), and the
  opponent's report flagging a quitter who left (forfeit after the grace and the wait), and the host dropping with the
  opponent's report flagging him DISC after the game is gone (the host forfeits; master before 2026-12-02 posted no
  forfeit).
- `queuecompat --blaze A --blaze2 B` (about 15 s): the queue folder checks with A queueing and B sending, then the
  reverse (C#'s files drained by Rust and Rust's by C#).
- `conformance --db` (about 130 s on C#): the same with server A on PostgreSQL, plus 136 database and HUT checks (an EASHL club game grouped by club in presence among them; HUT pack odds over 1,500 opened packs)
  and the EASHL report path (`eashl.rs`: a club game's two reports onto both clubs' records, its club-game post, a
  Drop-In's player lines, a lobby never started, the stats and boards they feed; HUT's Online Seasons board)
  (`dbchecks.rs`): a Versus match's two reports to `reports_vs` and the result post, an OTP lobby's reports to
  `reports_otp`; then on a reset database a server with `GameReportTrust: Off` writes user settings, clubs (create,
  taken name, join, members, find, leave), a known user and reports (games / reports_vs / reports_otp, legacy games_l /
  reports_l, attribute names holding SQL: the column allow-list), and a second server on the same database reads them
  back (settings, the club in the session at sign-in, an offline id from known_users, the club and its members) and
  must leave the schema unchanged; last HUT on an empty database, as a new install has it (C# before PR #247 turned
  HUT off there: [../servers/blaze.md](../servers/blaze.md) Gotchas): login, gamerSetInfo, the starter pack. PostgreSQL is a
  `postgres:16-alpine` container (`pg.rs`; Docker approved by the user 2026-11-28): local image only (never pulled),
  named `rs-linux-pg-<conf|bench|compat>-<pid>`, `--rm`, published on 127.0.0.1 only, no volume, a `timeout 3600`
  inside so it ends within the hour even if the harness dies, placeholder credentials; SQL runs through `docker exec
  psql`. The harness removes it on exit. Without Docker, `RINKSIDE_PG_BIN=<folder of initdb, pg_ctl and psql>` makes a
  throwaway cluster of that PostgreSQL in the temp folder instead (`rs-linux-pg-*`), deleted on exit; a killed harness leaves it running (`pg_ctl stop -D <folder>`).
- `hutpacks` (under a minute, needs PostgreSQL): only the HUT pack checks: buying, and the odds of 300 Peewee, Standard,
  Premium, Jumbo and Legacy packs each, Change Team cards among them.
- `hutcards` (15 s, needs PostgreSQL; part of `conformance --db`): head coach cards (name, picture, boosts, rarity, a squad's own coach,
  the auction search), Change Team cards (applied, refused, sold, a new card set), Equip Best Team, the Jerseys and Logos searches and that every card is sent with all its stats and strings.
- `hutmarket` (20 s, needs PostgreSQL; part of `conformance --db`): the auction house (bids, Buy Now, card offers, each
  refusal's error, a card re-rated while listed), that a traded card is the same to both clubs before and after, every filter of the Search screen as the game sends it (quality, nationality, position, league, team, prices, item types, pages), and that every Single Player opponent has 18 skaters and 2 goalies,
  with clubs whose lineup is broken in six ways.
- `hutreset` (under a minute, needs PostgreSQL; part of `conformance --db`): a server start on an older `ClubsGeneration` deletes
  every club, and a new one gets its coins, starter pack, squad and market.
- `hutawards` (about 4 minutes, the shortest game that pays; needs PostgreSQL): the award rates sent to the game and the coins
  of finished HUT games, offline, online, over the cap, and under, at and a day after the daily limit on offline coins.
- `leaders --match <rinkside-match> [--hold s]` (about 10 s, needs PostgreSQL; `leaders.rs`): the leaderboards by period end to
  end, this Blaze and a real match server asking each other. EASHL games a second or a minute on each side of the week's and
  the month's start, read as the game does (by place in the tree) and as the website does, then the leaders' tags. Last, 585 players and 14,000
  made-up reports (production's size): the first count of every board must answer in 5 s (`boards-full.json`, to compare two
  builds; `postgres-slow.log`). PostgreSQL built without LLVM has no JIT, so a JIT slowdown shows only on one that has it.
- `dbpool` (under 30 s, needs PostgreSQL; `dbpool.rs`): 48 clients ask at once, go quiet, ask again as connections close, and
  after PostgreSQL dropped every connection. The HUT checks with `RINKSIDE_TEST_DB_IDLE_MS=50`, and the match harness' `gmc`
  checks with `RINKSIDE_TEST_LEAGUE_IDLE_MS=5`, run with connections and parsed leagues dropped all the time.
- `bench` runs on Linux too (2026-12-26): `--blaze` a script with `exec taskset -c 0,2 <server>` holds the server to two cores.
- `eashlstats [--blaze2 B] [--data dump.sql]` (about 25 s with two builds, needs PostgreSQL; `statsquery.rs`): every EASHL stat group
  at every position, every player's career and lobby card, and the player boards, over 60 players and 600 made-up games, then
  again with later columns and tables missing. Fails when a database connection holds over 14 MB afterwards. With `--blaze2`
  (a build from before the change) both must give the same answers, listed in `differences-*.txt` if not: run it for any change to
  `eashl_stats::count_sql`. `--data` (with `RINKSIDE_PG_BIN` only) asks about a `pg_dump` of `reports_otp`, `games`,
  `eashl_games`, `eashl_outcomes`, `eashl_walkovers`, `forfeits` and `forfeit_players` instead (571 players: 110 s). 2026-12-23, that data,
  17 connections: 743 MB before the query was rewritten, 92 MB after, no answer different.
- `dbcompat --blaze A --blaze2 B` (about 15 s): the schema each makes on an empty database (pg_dump, compared), then
  the write checks with A and the read checks with B, then the reverse. Writes `dbcompat.json` and `schema-0.sql`,
  `schema-1.sql`.
- `bench [--clients 50,200,500] [--runs 3] [--idle-secs 30] [--ping-ms 2000] [--games] [--db]`: per client count and run, a fresh
  server; start-up time (spawn to core, API and redirector answering); idle memory after 3 s; then N synthetic games at
  once take the redirector and the sign-in above (sign-in rate, latency p50/p95/p99 of every sign-in request), and idle
  with a ping every 2 s while Blaze pushes presence (ping latency). The server process is sampled every 100 ms: CPU
  time, working set, private bytes, peaks per phase, and the CPU other processes used meanwhile (`others_cpu_pct_*`).
  Medians of the runs in `results`. `--games` adds a games workload between sign-in and idle (`games` in each
  result): pairs make a lobby (createGame, joinGame, the host starts it), both leave, then every client searches for a
  Versus match at once and waits for its game; latency per step (`steps_ms`: create_game, join_game, join_to_setup,
  advance_game_state, remove_player, start_matchmaking, search_to_game, the last bound by the 5 s matchmaking tick)
  and the phase's CPU and memory (`games.phase`). `--dedicated`: `--games` with every game on `rinkside-relay`, as in
  production (`--clients 10000` makes 5,000 matches). `--relayed`: `--games` with every game on an H2H relay (the
  provider in the server's process, ZamboniTopology Relayed), so each create and join also goes through ZProtocol.
  `--db`: the server on a PostgreSQL container emptied before each run
  and seeded with 50 clubs; after sign-in each client saves and loads a user setting and lists clubs (`findClubs`),
  timed as `settings_save_ms`, `settings_load_ms`, `club_list_ms`. Writes `bench.json` and per run `run-<n>-<i>/samples.jsonl`, `result.json` and the
  server's folder. `$env:RINKSIDE_PG_PROFILE = "1"`: the container runs `pg_stat_statements` (planning tracked too) and
  each run writes the games / HUT phase's 60 costliest statements to `run-<n>-<i>/pg-statements.txt` (total, exec and
  plan ms, calls, rows, query). Its times leave out the commit's WAL flush: sample `pg_stat_activity` wait events for
  that.
- `baseline [--impl csharp|rust] [--final]`: `bench` with the defaults, then also writes
  `crates/blaze-harness/baselines/<impl>-<date>-provisional.json` (`--final` drops `-provisional`: use it only on a
  quiet machine). The machine record has CPU, cores, RAM, OS, .NET, rustc and the git commit, no host or user names.
  `rinkside-match-harness compare A.json B.json` diffs two baselines (same `impl` / `results` keys).

Output: `out/blaze-harness/<command>-<UTC time>/` unless `--out` is given.

The codec has its own check: `cargo run --release -p rinkside-blaze-proto --bin blaze-proto-check` (golden fixtures,
truncations, mutations, crafted attacks; report `out/blaze-proto/check.json`). Regenerating the fixtures after a server
change: build `crates/blaze-proto/golden-gen/GoldenGen.csproj` like `online/blazeserver` (BlazeSDK and
ZamboniCommonComponents beside the repo) and run `GoldenGen.exe <repo root> online/rust/crates/blaze-proto/fixtures`.

### The Rust harnesses on Linux (Docker)
The match, relay, data-tool and Blaze harnesses run on Linux too (the Blaze harness without `bench`, `baseline` and
`--db`: see the Blaze block below). From PowerShell on the
dev PC, with local images only (`rust:1` is Debian 13 with rustc and Python 3.13; `python:3.12-slim` for Python 3.12;
`mcr.microsoft.com/dotnet/sdk:8.0` for the C# relay). Named volumes keep the build off the Windows bind mount:
`rs-linux-cargo` (crates.io cache), `rs-linux-target` (target dir), `rs-linux-golden` and `rs-linux-bench` (the `out/`
of the golden check and the match bench, so their files are on ext4). Results and what differed:
[../servers/rust-linux.md](../servers/rust-linux.md). Windows PowerShell 5.1 drops double quotes inside native
arguments, so keep `bash -c` commands free of them (or put them in a script).

    $repo = (Resolve-Path .).Path   # the checkout
    $m = @('-v', "${repo}:/work/repo", '-v', 'rs-linux-cargo:/usr/local/cargo/registry', '-v', 'rs-linux-target:/target',
           '-e', 'CARGO_TARGET_DIR=/target', '-w', '/work/repo')
    # build: every server and tool crate (not the launcher, setup or Blaze harness)
    docker run --rm --name rs-linux-build @m rust:1 timeout 3000 bash -c 'cd online/rust && cargo build --release -p rinkside-match -p rinkside-match-harness -p rinkside-relay -p rinkside-relay-harness -p rinkside-node -p rinkside-datatools -p rinkside-blaze-proto'
    # match server: RINKSIDE_WEB_ROOT because the binary is not under online/rust/target; --exe is also the
    # Rust "other" impl of a Python run, so the mixed checks run both ways
    docker run --rm --name rs-linux-match @m -e RINKSIDE_WEB_ROOT=/work/repo/online/matchserver/web rust:1 timeout 2400 /target/release/rinkside-match-harness conformance --impl rust --exe /target/release/rinkside-match
    docker run --rm --name rs-linux-match @m -e RINKSIDE_WEB_ROOT=/work/repo/online/matchserver/web rust:1 timeout 2400 /target/release/rinkside-match-harness conformance --impl python --exe /target/release/rinkside-match
    # relay, Rust (rinkside-node must sit beside the harness: it does in /target/release)
    docker run --rm --name rs-linux-relay @m rust:1 timeout 900 /target/release/rinkside-relay-harness conformance --slow --exe /target/release/rinkside-relay
    # relay, C#: a self-contained linux-x64 publish, offline from the host's NuGet cache (NLog 6.2.0 and the 8.0.26
    # linux-x64 runtime packs must be in it); sources copied so the checkout stays read-only. ZamboniDedicated needs
    # none of the sibling C# repos.
    docker run --rm --name rs-linux-zamboni -v "${repo}:/work/repo:ro" -v "$env:USERPROFILE\.nuget\packages:/nuget:ro" -v rs-linux-target:/target mcr.microsoft.com/dotnet/sdk:8.0 timeout 900 bash -c 'cp -r /work/repo/online/zamboni/ZamboniDedicated /tmp/z && cd /tmp/z && rm -rf bin obj && dotnet publish ZamboniDedicated.csproj -c Release -r linux-x64 --self-contained true --source /nuget -p:RuntimeFrameworkVersion=8.0.26 -o /target/zamboni'
    docker run --rm --name rs-linux-relay @m rust:1 timeout 900 /target/release/rinkside-relay-harness conformance --slow --exe /target/zamboni/ZamboniDedicated
    # data tools: the game folder read-only, out/ on a volume (ui_patch's case makes a hard link); python:3.12-slim
    # for the Python the scripts are checked against on Windows (3.13 changes art_pack's gzip header)
    docker run --rm --name rs-linux-golden @m -v 'D:\NHL Legacy\game:/game:ro' -v "${repo}\generated\default:/gen:ro" -v rs-linux-golden:/work/repo/out python:3.12-slim timeout 3000 /target/release/datatools-golden --game /game --python python3 --generated /gen
    # benches (out/ on a volume; copy bench.json out of it afterwards)
    docker run --rm --name rs-linux-bench @m -v rs-linux-bench:/work/repo/out -e RINKSIDE_WEB_ROOT=/work/repo/online/matchserver/web rust:1 timeout 3000 /target/release/rinkside-match-harness bench --impl rust --exe /target/release/rinkside-match --out out/match-bench-rust
    docker run --rm --name rs-linux-bench @m rust:1 timeout 1800 /target/release/rinkside-relay-harness bench --exe /target/release/rinkside-relay
    # the glibc a binary needs
    docker run --rm --name rs-linux-glibc @m rust:1 bash -c 'objdump -T /target/release/rinkside-node | grep -o GLIBC_[0-9.]* | sort -uV | tail -2'

    # Blaze harness: its own target dir; rinkside-relay and rinkside-node must sit beside the harness (they do).
    # --init: a PID 1 that reaps, so a killed relay does not linger as a zombie of `timeout`.
    $b = @('-v', "${repo}:/work/repo", '-v', 'rs-linux-cargo:/usr/local/cargo/registry', '-v', 'rs-linux-target:/target',
           '-e', 'CARGO_TARGET_DIR=/target/blazeh', '-w', '/work/repo')
    docker run --rm --init --name rs-linux-blazeh-build @b rust:1 timeout 3000 bash -c 'cd online/rust && cargo build --offline --release -p rinkside-blaze -p rinkside-blaze-harness -p rinkside-relay -p rinkside-node'
    docker run --rm --init --name rs-linux-blazeh-rust @b rust:1 timeout 2400 /target/blazeh/release/rinkside-blaze-harness conformance --blaze /target/blazeh/release/rinkside-blaze --out /work/repo/out/blaze-harness/linux-rust
    # C# Blaze: CI's linux-x64 publish, offline from the host's NuGet cache (8.0.26 runtime packs). The checkout and the
    # sibling repos (BlazeSDK, ZamboniCommonComponents, ZProtocol; here from D:\rinkside-wt\_deps) are mounted read-only
    # and copied into CI's sibling layout under /w without their Windows bin/obj. The C# provider's relays run in
    # Blaze's process, so no ZamboniDedicated build is needed.
    docker run --rm --name rs-linux-blazeh-csharp -v "${repo}:/src/repo:ro" -v 'D:\rinkside-wt\_deps:/src/deps:ro' -v "$env:USERPROFILE\.nuget\packages:/nuget:ro" -v rs-linux-target:/target mcr.microsoft.com/dotnet/sdk:8.0 timeout 1200 bash -c 'mkdir -p /w/repo/tools && cp -r /src/repo/online/blazeserver /src/repo/online/zamboni /w/repo/tools/ && cp -r /src/deps/BlazeSDK /src/deps/ZamboniCommonComponents /src/deps/ZProtocol /w/ && find /w -type d \( -name bin -o -name obj \) -prune -exec rm -rf {} + && cd /w/repo/online/blazeserver && dotnet publish BlazeServer.csproj -c Release -r linux-x64 --self-contained true -p:PublishSingleFile=true -p:InvariantGlobalization=true --source /nuget -p:RuntimeFrameworkVersion=8.0.26 -o /target/blazeh/csharp-blaze'
    docker run --rm --init --name rs-linux-blazeh-csharp @b rust:1 timeout 2400 /target/blazeh/release/rinkside-blaze-harness conformance --blaze /target/blazeh/csharp-blaze/blazeserver --out /work/repo/out/blaze-harness/linux-csharp
    # results, gameservers and queuecompat (--blaze A --blaze2 B) run the same way. bench and baseline exit 2 off
    # Windows (metrics.rs is Windows APIs); --db is Windows-only too: pg.rs drives PostgreSQL through the docker CLI
    # and `docker exec psql`, which no harness image has.

Reports go under `out/` of the checkout (match and relay conformance) or of the volume (golden, match bench). The
harnesses need nothing installed in the images: `rust:1` has `python3` (the match harness runs `python3` off
Windows), objdump and the C toolchain for the bundled SQLite and zlib.

### Rust (`online/rust`)
`cargo test --release --workspace -q` runs inline `#[cfg(test)]` tests in crates `builder` (`install.rs`, `xdvdfs.rs`), `core` (`config.rs`, `http.rs`, `launch.rs`, `mover.rs`, `packs.rs`, `runner.rs`, `updater.rs`), `launcher` (`app.rs`), `matchserver` (`gmconnected/roster_tests.rs`: test_gmc_roster.py's overlay and roster save cases), `node` (`auth.rs`, `config.rs`, `node.rs`, `ship.rs`, `zprotocol.rs`) and integration tests `crates/node/tests/control.rs` (real TCP control connections, fake-relay children, own UDP port range per test: reserve/join/leave/destroy, crash and self-stop hold the port until destroy, bind failure moves to next port/gives up after three tries, hung relay killed after 5 s, h2h forwarding and port-alert hysteresis, blocked sources) and `crates/node/tests/link.rs` (a fake Blaze accepts the node link: events and heartbeats, wrong key rejected, replayed frame rejected, silent Blaze lost after 5 s, relay crash while the link is down, drain frame, observer hello/revoke). `build.ps1` (Windows) runs `cargo build --release --workspace` then the tests; `build-linux.sh` runs `cargo test --release --workspace -q` before bundling (CI `ci-linux.yml`, Ubuntu 22.04). The node's golden vectors (`auth.rs`, `zprotocol.rs`) are shared with Blaze's C# side (`test_node_link`) and the match server (`ticklog_mac_matches_the_match_server`).

### CI (`.github/workflows`)
`ci.yml` (pushes and PRs to master/staging): job `matchserver` (match server unittest discover; `py_compile` of `roster_xbox.py roster_default.py roster_pack.py gen_import_trace.py ui_patch.py xpr2.py art_x360.py art_pack.py`; `bash -n tools/deploy/setup.sh`; tools tests `test_bench_pair test_rig_report test_spectate_texts test_digest_compare test_probe_ticks`), job `windows-tools` (`test_ranked_player_display.ps1`), job `blazeserver` (publishes linux-x64 and linux-arm64 builds against sibling checkouts of BlazeSDK/ZamboniCommonComponents/ZProtocol at pinned commits). The game itself is not built in CI (recompiled code and the SDK build are not in git). `ci-linux.yml` builds the Linux launcher, setup and installer and runs the Rust tests. No rig in `tools/` runs in CI (they need the game and a GPU).

### Deploy-script container harnesses (`tools/deploy/test`)
Run from Git Bash on Windows with Docker Desktop. Each check prints `ok`/`FAIL`; results go to `out/<name>/results.log`; exit code = number of failures.
- `slots.sh`: the production blue/green scripts (`setup.sh`, `blaze_deploy.sh`) in a throwaway container (`python:3.12-slim` + `stubs/` for `systemctl` (runs the units' ExecStart), `curl`, `psql`, `docker`, `iptables`, `journalctl`, `sudo`, `swapon`, `apt-get`, and Postgres beside it) with the real linux-x64 Blaze build and match server; a stand-in game (`test_slot_client.cs`) holds games. Covers: setup dying partway (`fault/cp`: old services still run; re-run still moves the result queue and certificate), migrating the single `nhl-blaze` into slot a (re-run changes nothing), `nhl-blaze-deploy` switching/refusing while the idle slot drains/rolling back, unsafe paths and links refused, failed health check leaves the slot on its previous build, a starting slot reloads HUT card tables without a missing-file window, a drained slot's leftover result posts go out when started by hand, and the staging `deploy.sh` (stub docker). First run builds `out/slots` (`REBUILD=1` rebuilds; the client needs `online/blazeserver` built Debug); `KEEP=1` keeps the containers. Containers `bgtest-slots`, `bgtest-slots-pg`, network `bgtest-slots-net`.
- `staging.sh`: staging layout on local Docker (`tools/deploy/staging/compose.yml`, project `rinkside-staging`, host ports 42124/16767/16768): `install.sh`'s config part on a single-Blaze folder of before, then `deploy.sh` three times (into slot b; into slot a while b holds a game; refused while b drains; b exits 0 and stays down). Run after `slots.sh` (reuses its Blaze build and client). `host/ln` makes `ln -sfn` behave as a junction on Windows.
See [deploy-and-operations.md](deploy-and-operations.md) for what the scripts under test do.

## 11. NHL_* test switches

Environment variables read by the game (`offline/`, `online/client/` and `shared/`), the Blaze server and the relay that exist for tests and rigs.
Rigs set most of them; set them yourself with `-Env` or `$env:...` before launching.

Controller, input, display
| Variable | Where | Effect |
|---|---|---|
| `NHL_DEV_PAD=<file>` | `shared/diagnostics/dev_pad.cpp` | scripted controller (section 8) |
| `NHL_DEV_PAD_REAL=1` | `shared/diagnostics/dev_pad.cpp` | merge the real controller into the scripted pad |
| `NHL_INPUT_FOCUS=1` | `shared/diagnostics/dev_pad.cpp`, `shared/input/input_block.cpp` | real controller reaches only the copy whose window is in front (default for multi-copy rigs) |
| `NHL_INPUT_POLL_MS=<ms>` | `shared/input/input_block.cpp` `nhl::input_poll::ReuseTicks` | a pad poll's answer is reused for this many ms (default 4; 0 = poll on every call, the old behaviour) |
| `NHL_FPS_CAP=<n|-1>` | `shared/performance/frame_pacing.cpp` `Configure` | overrides the launcher's cap; -1 uncapped (also turns vsync off); ignored (with a warning) in lockstep netplay |
| `NHL_MENU_UNCAPPED=1`, `NHL_EARLY_VBLANK=0` | `shared/performance/frame_pacing.cpp` | with an uncapped run: do not cap menus / turn off early vblank |
| `NHL_TEST_LIGHT=1` | `tools/e2e/online_local.ps1` only | light copies (section 2) |
| `NHL_VK_BACKEND=1`, `NHL_VK_FULLSCREEN`, `NHL_VK_WINDOW=WxH`, `NHL_VK_SS`, `NHL_VK_SHADOW_FILTER`, `NHL_VK_SHADOW_BLUR`, `NHL_VK_DIAG_FILE` | renderer (`shared/renderer/core/nhl_vk_backend.cpp`) | set by rigs; see [../renderer.md](../renderer.md) |
| `NHL_DEV_OVERLAYS=1` | `shared/app/nhllegacy_app.h` `OnCreateDialogs`, `shared/renderer/core/nhl_overlay.cpp` | keeps the SDK's developer overlays (F3 debug, F4 settings, backtick console; unregistered otherwise) and shows the F1 menu's Developer page |
| `NHL_MENU_SPEED=0` | `shared/frontend/menu_speed_assets.inc` `PrepareMenuSpeedAssets` (included by `shared/frontend/branding_assets.cpp`, which also puts the value in its cache stamp) | serve the stock menu movies instead of the patched faster ones |

Boot and profile
| Variable | Where | Effect |
|---|---|---|
| `NHL_FAST_BOOT=<x>` | `shared/app/fast_boot.cpp` | guest clock x`<x>` (needs > 1) from launch until the main menu background `nhlmainmenubackground.big` opens, then back to x1; off by default (decision 2026-11-12, `documentation/workflows/test-speed.md`). Never reverts with a profile that has not finished the first-run prompts |
| `NHL_PROFILE_NAME=<name>` | `shared/profile/profile.cpp`, `account.cpp`, `chat.cpp`, `voice.cpp`, `branding_assets.cpp`, `online/online.cpp` | profile / gamertag of the copy (rigs: `Player<N>`); also `NHL_PROFILE_ID` (online.cpp) |
| `NHL_LOG_ASSET_OPENS=1` | `shared/filesystem/loose_tree_device.cpp` | log every asset open with time (`[asset-open]`, `[db-open]`); how rigs find screens |
| `NHL_APT_TRACE=1` | `shared/frontend/apt_trace.cpp` (hook `sub_833FBEA0`, the shared empty stub that retail points the ActionScript Trace callback at) | logs the front end's `trace()` lines as `[apt] ...`; rigs gate menu presses on them; `online::OnAptTrace` always receives them (lobby positions) |
| `NHL_UPDATE_POLL_S=<s>` | `online/client/social/chat.cpp` | how often the game asks for the update notice (default 60 s); the slot-switch rig uses 5 |
| `NHL_LOBBY_PICTURES_TEST="[*]label[=url],..."`, `NHL_LOBBY_PICTURES`, `NHL_LOBBY_PICTURES_LOG` | `online/client/lobby/lobby_pictures.cpp` | fake the player list for the lobby/menu picture + verified badge (`*` = verified); used by `verified_badge_test.ps1` |

Determinism and probes (lockstep-sensitive: they change what the simulation reads or draws)
| Variable | Where | Effect |
|---|---|---|
| `NHL_PROBE=1` | `online/client/diagnostics/probe.cpp`, `probe_digest.cpp` | probe build: press-to-effect latency of scripted presses (L1b), sim CPU per module/pass (R3, rolling every 300 A ticks `[probe] last 300 A ticks: ...`), and a fine digest after every A tick to `probe_digest_<pid>.csv` (columns `index,sub,frame,all,puck,home,away,goalies,state` + the state group's raw parts `ad_a8,ad_ac,ad_1aa,ad_1ac,ad_1b0,ad_1b4,stats` + `a_us,live`); summary POSTed to `/api/netstats` 15 s after the last A tick. Off: one load and a branch per hook |
| `NHL_DET_TICKCLOCK=1` | `online/client/netplay/det_clock.cpp` | drive the guest ns stopwatch (0x83BF9248) from the sim tick: re-based at match load, held until the first A tick (AI0 `sub_8340A670`), then base + ticks x 16,666,667 ns. Open wall-clock readers remain (see its header, `documentation/archive/netcode-research/a5-wallclock-readers.md`) |
| `NHL_DET_RNGSEED=<u32>` | `online/client/netplay/netplay_hooks.cpp` | pin the boot seed |
| `NHL_DEV_BENCHSEED=<u32>` | `shared/diagnostics/dev_bench_seed.cpp` | re-seed the main RNG at every A tick from the seed and the A tick number, and set the gameplay seed (AD+0xAC) at the first one, so every offline run replays the same match (`BenchATicks()` powers the pad's `tick`) |
| `NHL_DET_CAMGATE=1|0` | `online/client/netplay/sim_camera_gate.cpp` (also read in `shared/gameplay/camera_director_lock.cpp`, `online/client/spectating/observer.cpp`) | camera cut-in gating A8 (`sub_83462E58`, `sub_834C6C90`): "a cut-in camera is live" depends only on shared sim state. On in every online game by default; `=1` turns it on elsewhere, `=0` forces it off |
| `NHL_DET_SIMRNG=0` | `online/client/netplay/sim_rng.cpp` | turn OFF the online per-A-tick RNG re-seed (default on online; seed = relay port mixed with A ticks since StartMatch `sub_8313E798`) |
| `NHL_DET_SYNCJOBS=1` | `online/client/netplay/sim_sync_jobs.cpp` | D11: run every EA::Jobs job kicked inside a live-play sim pass at once on the sim thread (hook on kick `sub_826FFA00`); `NHL_DET_PASS_TIMER=1` logs sim pass wall time and CPU cycles |
| `NHL_MENU_PROBE=<file>` | `shared/diagnostics/menu_probe.cpp` | menu latency/pacing probe events (`press`, `release`, `poll`, `tick`, `fe`, `open`, `close`, `ion`, `swap`, `present`), buffered, written every 100 ms by its own thread |
| `NHL_MIX_DUMP=<file>`, `NHL_MIX_STAMPS=<file>`, `NHL_AUDIO_JOBS=1` | `shared/diagnostics/audio_probe.cpp` | record the game's mix (for `music_check.ps1`), stamps, and a 5 s log of mixer job vtables |
| `NHL_NETPLAY=host|join:<ip>`, `NHL_NETPLAY_PORT` (47700), `_DELAY` (3), `_HASH_EVERY` (60), `_CLOCK`, `_FPS` (30, clamped 1..60), `_PAD`, `_RECORD`, `_HASH_RANGES`, `_HASH_FROM/_TO`, `_DUMP`, `_RAW`, `_SHOT_EVERY`, `_POLL_LOG` | `online/client/netplay/netplay.cpp`, `netplay_hooks.cpp` | the old lockstep netplay debugging mode (`netplay_local.ps1`) |

Feature test hooks
| Variable | Where | Effect |
|---|---|---|
| `NHL_TEST_SKATERS=3` | `online/client/lobby/session_settings.cpp` | a session this copy creates becomes 3 on 3 (once per run; the row still changes by hand). Set by `three_humans.ps1 -Format 3` |
| `NHL_3V3=1` | `online/client/match/three_on_three.cpp` | force 3 on 3 (`ThreeOnThree()`) offline; `NHL_3V3_OUTDOOR_ICE=0` turns the outdoor-ice fix off (`winter_rink_test.ps1`); `NHL_3V3_TRACE=1` traces overtime (`shared/gameplay/overtime.cpp`) |
| `NHL_3V3_TEST_PENALTIES=<string of 0/1>`, `NHL_3V3_TEST_GAP=<ticks, default 1200>`, `NHL_3V3_TEST_ROSTER=<n>` | `shared/gameplay/overtime.cpp` (hooks `sub_83324440`, which puts called penalties in the box, and `sub_8331A180`, counted as penalty-clock ticks) | call a minor on team 0 (home) / 1 (away) at each of the next stoppages, at most one per `<gap>` penalty-clock ticks; `_ROSTER` calls it on that roster skater only |
| `NHL_VERSUS_REPEAT=0` | `online/client/netplay/versus_repeat.cpp`, `observer_versus.cpp` | turns off the patched 2-player comm for Versus on the dedicated relay (on by default); every copy of a game must agree |
| `NHL_OBSERVER=1`, `NHL_OBSERVER_TOKEN`, `NHL_OBSERVER_STREAM=<host:port>`, `NHL_OBSERVER_MODE` | `online/client/spectating/observer_session.cpp`, `observer_walk.cpp`, `spectate_remote.cpp`, `rink_feed.cpp` | internal observer copy that watches a game with no user input and muted sends (see [../online/spectating.md](../online/spectating.md)) |
| `NHL_ONLINE`, `NHL_ONLINE_SERVER`, `NHL_ONLINE_IP`, `NHL_ONLINE_TRACE`, `NHL_ONLINE_TUNNEL`, `NHL_ONLINE_TICKET`, `NHL_ACCOUNT_TOKEN`, `NHL_MATCH_SERVER` | `online/client/network/online.cpp` etc. | native online mode, set by `online_local.ps1` / `online_test.ps1` (see [../online/client-online.md](../online/client-online.md)) |

Server side (Blaze and relay; read by C#, not the game)
| Variable | Where | Effect |
|---|---|---|
| `NHL_TEST_PERIOD_LENGTH=<minutes>` | `online/blazeserver/ServerGame.cs` | every game's `PeriodLength` attribute, whatever the session asks; the game clock ignores it (test rigs only; `otp_match.ps1 -PeriodMinutes`) |
| `NHL_TEST_PERIOD_SECONDS=<s>` | `online/client/match/period_length.cpp` (`sub_83475D50`) | caps a period's length on the game clock (normally 1200 s, 300 s for some overtimes); sim state, so every copy of a match needs the same value (test rigs only; `otp_match.ps1 -PeriodMinutes`) |
| `NHL_TEST_EVENTS=<tick>:<op>;...` | `shared/diagnostics/test_events.cpp` (after each A tick, `online/client/netplay/sim_sync_jobs.cpp`) | make the event happen instead of waiting for it: `goal:home`/`goal:away` (a shot the game counts itself: scorer, replay, stats, banner), `end` (the period clock to 1 s, every later period 1 s), `log`. Ticks are live-play A ticks (sim state, so all copies of an online match agree). An EASHL match to its post-game in ~2 min of play: `otp_match.ps1 -ToEnd -Env "NHL_TEST_EVENTS=120:goal:home;240:end"`; one offline goal: `scorer_banner_test.ps1 -Goals 1 -ExtraEnv NHL_TEST_EVENTS=120:goal:home` (needs an absolute `-GameRoot`) |
| `RINKSIDE_TEST_PROGLEVEL=<n>` | `online/blazeserver/Components/Blaze/UtilComponent.cs` | every player's saved EASHL pro level (17 new ... 0 top), see [../servers/blaze.md](../servers/blaze.md) |
| `RINKSIDE_TEST_STATS="Group:index=value,...;..."` | `online/blazeserver/EashlStats.cs` | those EASHL stat values for every player (e.g. `StatPerformanceTracker:0=40,5=25` = 40 games, 25 wins) |
| `NHL_TEST_CORE_HOST=<addr>` | `online/blazeserver/Components/Blaze/RedirectorComponent.cs` | the redirector sends every game to that address (a delaying proxy) |
| `NHL_DEDICATED_OBSERVER_KEY` | Blaze `Program.InitConfig` and the relay | key for observer mint (random per rig run) |
| `NHL_DEDICATED_LAG="<profile>[;<profile>...]"` | `online/zamboni/ZamboniDedicated/LagSim.cs` | test-only per-player network trouble |
| `NHL_DEDICATED_LAGKICK=0|vote` | `ZamboniDedicated/Dedicated.cs` | 0 turns the lag kick off; `vote` leaves only the sync vote |
| `NHL_DEDICATED_DUPLICATE=1` | `ZamboniDedicated/Protocol/ReliableConnection.cs` | every connection always gets every packet twice (experiment L3) |
| `NHL_DEDICATED_TICKCLOCK=1`, `_LOBBY_GROUP`, `_CATCHUP`, `_RTT_RESEND`, `_DESYNC_KICK_MS`, `_TICKLOG`, `_TICKLOG_SAMPLE`, `_TICKLOG_DAYS`, `_OBSERVER_MAX`, `_BIND` | `online/zamboni/ZamboniDedicated` | relay tuning switches (see [../servers/zamboni.md](../servers/zamboni.md)) |
| `RINKSIDE_BLAZE_API`, `RINKSIDE_OBSERVER_KEY`, `RINKSIDE_RINK_KEY`, `RINKSIDE_OBSERVER_ALIAS` | match server / `rink_observer.ps1` / `online_test.ps1` | Blaze API URL and keys for the watcher lists, Watch button, rink feed; observer alias slot |

## 12. Other scripts in `tools/` (one line each)

Build and SDK (see [../build-and-sdk.md](../build-and-sdk.md)):
- `_env.bat`: shared build environment for all `tools\` drivers (repo root, SDK locations; overridable by setting variables first).
- `build_view.ps1`: runs a build script through the build view (a junction, `RINKSIDE_BUILD_VIEW`, default `<drive>\rinkside-view`) so every checkout compiles with the same paths and shares compiler and ThinLTO caches; a lock file (`<view>.lock`, dropped by the OS on exit) keeps two builds from retargeting the view; up to 60 min wait (`documentation/workflows/build-speed.md`).
- `_game_ffx_build.bat`, `_build_vkffx_incr.bat`: dev build `out\build\win-amd64-vk-ffx` through the view (the incremental one calls the former).
- `_build_vk_opt.bat`: optimized Vulkan build (`win-amd64-vk-opt`, the default for the rigs) through the view.
- `tools\e2e\pgo_capture.ps1`: plays seeded matches on the instrumented build and writes `tools\build\pgo\nhllegacy.profdata`, which `_build_vk_opt.bat` uses.
- `_build_vk_pgogen.bat`, `_build_vk_pgo.bat`: PGO stage 1 (instrumented, `NHL_PGO_INSTRUMENT` flushes the profile on Exit Game) and stage 2 (`-fprofile-use` with `pgo\nhllegacy.profdata`).
- `_build_vk.bat` (deprecated 2026-06-17, the plain non-FFX build is retired), `_build_beta.bat` and `_build_highcut_ffx.bat` (old hardcoded `e:\Repositories\...` paths), `_anim_compile.bat` (compiles only `shared/gpu/hooks/anim_capture.cpp`).
- `_ffx_sdk_configure.bat`, `_ffx_sdk_build_install.bat`, `_ffx_dll_build.bat`, `_sdk_build_rexruntime.bat`: configure/build/install the FidelityFX-enabled ReXGlue SDK (Release and RelWithDebInfo), the out-of-tree FFX DLL build in a short path (`%USERPROFILE%\_ffxbuild\vk`, MAX_PATH), and an incremental Release `rexruntime.dll`.
- `setup_sdk.ps1`: fetch, pin and patch the ReXGlue SDK (`tools/sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch`) and the vendored third-party dependencies (plume, XenosRecomp); idempotent.
- `_extract_textures.ps1`: texture auto-extraction build step: mirrored `.dds` tree from `_compiled/rendering` (and `fe`) for the loose-override loader (`LooseTreeDevice::BuildSynth`, drop edited `.dds` into `_loose_tex`).
- `release.ps1`, `stage.ps1`, `deploy_staging.ps1`: build+publish a release (also from `.github/workflows/release.yml`), build+publish the staging update (`release.ps1 -NoPublish` then `tools\deploy\publish_update.ps1`), deploy staging servers by hand as `deploy-staging.yml` does. See [../launcher-and-release.md](../launcher-and-release.md), [deploy-and-operations.md](deploy-and-operations.md).

Renderer bring-up and investigation (historical high-cut / plume path; many use hardcoded old paths `e:\Repositories\nhl-legacy-recomp\...`, so they are not runnable unmodified on this PC (inferred); see [../renderer.md](../renderer.md)):
- `_audit.ps1`, `_c5dump.ps1`, `_c5probe.ps1`, `_c5render.ps1`, `_c5renderdoc.ps1`: capture a frame (F10 arm, `NHL_HIGHCUT_FRAME_CAPTURE`), replay it in the plume window, probe a draw's registers/SSA output, render headless and run renderer checks, isolate a skinned draw for RenderDoc.
- `_live.ps1`, `_film.ps1`, `_highcut.ps1`, `_drawcache.ps1`, `_f4busyprobe.ps1`, `_snapprobe.ps1`, `_mtproducer.ps1`: plume co-run (live feed), filmstrip screenshots per N guest frames, plume bring-up triangle, F-5 draw cache measurement, F-4 busy/blocked probe, snapshot-cost probe, MT producer faithfulness test. Most need a person to drive the game into dense gameplay.
- `_vkfps.ps1`, `_vkshot.ps1`, `_vklongshot.ps1`, `_vknet.ps1`, `_vktest.ps1`, `_vkwindowshot.ps1`: early Vulkan-backend spikes (fps, screenshots, net-draw skip experiments, window capture).
- `run_beta.ps1`, `run_edram.ps1`, `run_oracle.ps1`: beta takeover replay launchers (kill when the capture PNG appears), EDRAM multi-pass replay, oracle capture through the base path.

Not read in detail (scope note): the bodies of the renderer-investigation scripts above beyond their header comments.

## 13. Writing a new rig (what the existing ones agree on)

New rigs should use `tools/e2e/rig/Rig.psm1` (`Import-Module ... -DisableNameChecking`), which does steps 1, 3 and 5
below and adds: every `Until`/`Pause-Rig` poll first checks each `Add-RigCopy` copy for process exit, `[FATAL]`,
`[sync-check]`/`[sync-vote]` desync lines and (with `-QuietSec`) a silent log, and the crash folder (`<exe>\logs`) for a
new `crash_*.txt` (copied to `<Out>\crashes`, summarised with its exception and guest function); `Complete-Rig` writes the
verdict block and `result.json` (checks, problems, crashes, steps, build hash, seed, `NHL_*`/`RINKSIDE_*` env with secrets
hidden) and returns the exit code (0 pass, 1 fail, 2 `-Setup` failure). The lock path comes from `-Lock`, else
`RINKSIDE_RIG_LOCK`, else `%TEMP%\RinkSide-game-run.lock`; the lock holds `pid=... rig=... started=...`, and one whose owner
process is gone is removed (an older rig's empty lock still counts as held). The failure modes it covers are listed in
its header and pinned by `tools/e2e/rig/test_rig.ps1`.

1. Take the game-run lock (create exclusively, retry every 15 s) and release it in `finally` once the games and servers are stopped.
2. Start servers with `online_test.ps1` and copies with `online_local.ps1 -DevPad` (pad files in `out\online-local\p<N>\pad.txt`).
3. Wait on log lines (`LogMatch`), never fixed sleeps, except where a screen cannot be detected; time-box every wait (`Until`).
4. Drive with dev-pad commands; use `shot <name>` after every step and on timeout; use `mark <text>` for things a log scan must find.
5. Record `Say` lines with elapsed seconds, `Verdict` lines per check, a final `result: PASS|FAIL`, and copy logs/screenshots/digests to `-Out`. That folder is the verifiable artifact required by `AGENTS.md`.
6. Always stop everything in `finally` (`online_test.ps1 -Stop`) and check for leftover `nhllegacy` and server processes.

Team Play retains the raw queue-index comparison, with an explicit initial offset
only when opening C1 logs match in ordinal/sequence. Its verdict uses
`tools/analysis/digest_compare.py --live-game-time`: live rows keyed by native AD+0xA8,
at least 30 common game ticks and identical full hashes on every common tick.
Local queue offsets can change during native frame alignment, so they are not
reliable match-wide identities. Raw CSVs are retained. Any failed verdict exits
nonzero. Comparing all common live state also catches mismatches starting before
the first observed kickoff; it does not use the old DIFFER-run-start filter.

For low-resource light rigs, `NHL_TEST_START_DELAY_MS=<0..10000>` optionally
staggers renderer launches (`tools/e2e/online_local.ps1`); zero/unset keeps the
normal launch behavior. The November 26 runner uses 2000 ms.

`three_humans.ps1` waits for that actual-live marker on every client (up to
180 seconds after faceoff entry, within the total budget) before starting
`-PlaySeconds`. Faceoff countdown time is excluded from the gameplay period.


## Keyboard gameplay check

On Windows or Proton, enable **Settings → Controller → Keyboard controls** and launch the Vulkan
game with `NHL_MENU_KBM_LOG=1` and no scripted pad. Save the game log and a screenshot of
Side Select for each run.

1. With no pad attached, start Play Now using the keyboard. Move the single player icon to a
   team. Once play starts, hold W+D and J+K together. The latest `[menu-kbm] player 1 in play`
   line should show `ls=(23170,23170) rs=(-23170,-23170)` with `buttons=0000`.
2. Release all four keys. Check that both sticks center. Press 3 and check that `rt` goes
   to 255 and back to 0. Press Tab to pause and use the arrows and Space to resume.
3. Open F1 while skating. Check that the sticks center and stay centered when closing F1
   until the held keys are released. Repeat after switching windows.
4. Repeat with one physical controller connected. Side Select should still have one player.
   Hold the physical right stick off center, then press W. Only the left stick should switch to
   keyboard control. Release W and check that the physical left stick controls skating again.
5. In **Customize → Settings → Controller Settings**, press K and confirm the screen stays
   on the controller preset. Click **Keyboard settings** and bind A to Backspace. Its former
   Space binding should move to the alternate B row. Return to the game without changing
   the native preset. Check that Space still confirms in menus, Backspace sends A on the ice
   and K moves the skill stick down without opening settings.
6. Check that F1 has no Controller tab. Restart the same profile and check the bindings
   again in **Controller Settings → Keyboard settings**. Restore keyboard
   defaults and check that Space sends A immediately. Save a copy of `nhl_enhancements.ini`
   before and after restoring defaults and check that `pad_remap` stays unchanged.
7. From a paused game, open Controller Settings and click Keyboard settings. Set **Open chat
   (online)** to G. Back out and resume play. Check that the button disappears and G opens
   nothing offline. With an online chat room available, G should open an empty draft and Enter
   should no longer open one. Verify Enter still sends, Esc cancels and Tab switches rooms.

## Controller lobby checks

With `RINKSIDE_SERVERS=rust` and matching client and server builds, run
`tools/e2e/otp_match.ps1 -FormatSwitch` with the usual game root and executable.
It stops before gameplay. Check the host and guest captures in the output shots folder,
including settings, setup, three, picked and expanded. The rig checks the guest cannot
request a switch, controller settings and bumper navigation, synchronized Skaters updates,
return to center and readying again on the other team. The separate `-JoinerInvite` run
captures the incoming card on Player3 and tests joining from it.


## Session browser

Run `tools/e2e/otp_match.ps1 -SessionGrid -Tunnel` against the local Rust servers.
Three clients enter the same Team Play room. Player1 hosts 5v5 and Player3 hosts 3v3.
Player2 moves right, confirms, and must reach the 3v3 Side Select without opening a
member action popup. Compare `p2_win_one_session.png` with `p2_win_sessions.png` in
the shots folder to verify that loading a second game keeps the same tile size.

### Custom lobby input

Run `tools/e2e/otp_match.ps1 -CustomLobby -Tunnel` with the local Rust servers. Player1
uses the scripted pad to create a protected room. Player2 clicks the second row, types the
password via window character messages and clicks Join. The check requires the server's
named-room join and room movie open. Window captures under the output's `shots` folder show
the editor, lobby list, password and session browser. Mixed-input scenarios set
`NHL_DEV_PAD_KBM=1` to let menu keyboard and mouse input reach a scripted pad.

### Pointer navigation

Run `tools/e2e/otp_match.ps1 -PointerMenu -Tunnel` with local Rust services. Two clients
exercise direct tile activation, controller Back, Lobby, session creation, confirmation,
side and position selection, ready, team and jersey pickers and the friends picker.
Review the output folder's `shots` PNGs alongside the two client logs. The test checks
Community by its native callback and requires position queries before the ready request.
