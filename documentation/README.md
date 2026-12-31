# RinkSide documentation: start here

RinkSide is a static recompilation of EA's NHL Legacy (Xbox 360, PowerPC) into a native x86-64 Windows program, built with
the ReXGlue SDK (a Xenia-derived runtime). Host-side C++ in `offline/`, `online/client/`, `shared/`, `shared/renderer/` and `shared/gpu/` hooks and wraps recompiled
game functions (`sub_XXXXXXXX`). It also re-implements Xbox Live far enough for the game's own EA Blaze online mode.
Around the game sit the Blaze server, the game relays (Zamboni) and the match server (each in C# or Python and in Rust),
a Rust launcher/installer (`launcher/`) and a release/deploy pipeline. This folder documents all of it for AI agents; it describes the branch it sits on, so verify
symbols with a quick grep before relying on them.

## How to use this documentation

1. Read this file, then [architecture.md](architecture.md) (one page: folders, programs, ports, how an online match comes about).
2. Pick the area doc from the table below. Each starts with a summary and a "Where is ..." table (concept -> file and symbol).
3. For a guest function address (`sub_8xxxxxxx`) go to [re/function-index.md](re/function-index.md); for a guest data address go to
   [re/function-index-globals.md](re/function-index-globals.md); to see which hooks one subsystem owns use
   [re/function-index-subsystems.md](re/function-index-subsystems.md).
4. Before hooking anything read [re/hooking-guide.md](re/hooking-guide.md) (one hook per guest function; lockstep rules).
5. Marks used in these docs: "(inferred)" = not shown by code, "(unknown)" = not established. Older prose docs (now in [archive/](archive/)
   and the topic folders) are classified in [existing-docs-map.md](existing-docs-map.md): CURRENT, DESIGN or HISTORY.
6. Rules that bind agents (testing, no AI attribution, production read-only) live in `AGENTS.md` and `CLAUDE.md`, not here.

## Repository layout

| Folder | What is in it |
|---|---|
| [`offline/`](../offline/) | Franchise, roster upgrades, PWHL and mod loading |
| [`online/`](../online/) | Multiplayer client hooks and UI in `client/`, plus servers and relays |
| [`shared/`](../shared/) | Startup, filesystem, gameplay, input, media, rendering and diagnostics |
| [`launcher/`](../launcher/) | Desktop app, setup, installer and their shared Rust library |
| `shared/renderer/`, `shared/gpu/`, `shared/assets/windows/`, `shared/assets/`, `tools/sdk/` | Rendering, resources and SDK patches |
| `tools/build/` | Build drivers (`_game_ffx_build.bat`, `_build_vk_opt.bat`, ...), `_env.bat`, `setup_sdk.ps1`, `fetch_thirdparty.ps1` |
| `tools/e2e/` | Game rigs and their helpers (`online_test.ps1`, `otp_match.ps1`, `three_humans.ps1`, `rig/`, `run_suite.ps1`), launcher tests |
| `tools/archive/` | Retired build drivers and renderer probes (reference only) |
| `tools/release/` | Cutting a release: `release.ps1`, `stage.ps1`, packaging scripts |
| `online/matchserver/`, `online/blazeserver/`, `online/zamboni/`, `online/rust/` | Servers, relays and conformance harnesses |
| `tools/deploy/` | Server packages, deploy, staging (`deploy_staging.ps1`), update and roster publishing |
| `tools/content/` | Roster, art, music and GM Connected pipeline, with `data/` |
| `tools/codegen/` | Generators whose output is committed alongside the client features |
| `tools/analysis/`, `tools/re/` | Rig/bench output readers; reverse-engineering and debugging helpers |
| `tools/tests/` | C#, C++ and server test harnesses |
| `tools/tunables/` | Tunable schema builders and data |
| `tools/archive/` | Retired probes (reference only) |
| `documentation/` | These docs; `archive/` holds old plans, prompts and logs, `reference/` the NHL 12 decomp notes |

## Documentation files

| File | What it covers |
|---|---|
| [investigations/2026-12-14/index.md](investigations/2026-12-14/index.md) | 2026-12-14 production log review: SDL audio device-change crash (SDL patch), Versus team select / allocation walk / script pop / draft team-count guards, desync evidence (different players behind objects) |
| [investigations/2026-12-08/index.md](investigations/2026-12-08/index.md) | 2026-12-08 production log review: the 32-team draft board's 30-team rebuild (heap overwrite on draft day), series query native, open allocator 7 overwrite |
| [investigations/2026-12-04/index.md](investigations/2026-12-04/index.md) | 2026-12-04 production log review: crash guards added (sites 1-5, component lookups, input slot, career set-up), the open 32-team fantasy draft layout bug |
| [investigations/2026-11-28/index.md](investigations/2026-11-28/index.md) | 2026-11-28 production log review: 17 issue handoffs with evidence, and what came of each (outcomes) |
| [bootstrap.md](bootstrap.md) | Setting up a clean machine: SDK, toolchain, first build |
| [macos.md](macos.md) | Apple Silicon client, Metal build, online play and controls |
| [macos-release.md](macos-release.md) | Mac checks, release settings, signed launcher updates and publication safeguards |
| [linux.md](linux.md) | Linux and Steam Deck (Proton) |
| [windows-arm64.md](windows-arm64.md) | Windows on ARM (ARM64): native win-arm64 build, status, install, env vars |
| [archive/](archive/) | Old plans, kickoff prompts, handoffs and investigation logs (the former `docs/`), classified in existing-docs-map.md |
| [architecture.md](architecture.md) | Whole system: top-level folders, programs, ports, threads, files, how an online match comes about |
| [build-and-sdk.md](build-and-sdk.md) | Toolchain, `CMakeLists.txt`, `scripts/*.bat`, pinned and patched ReXGlue SDK, codegen to `generated/`, build caches |
| [re/hooking-guide.md](re/hooking-guide.md) | How hooks work (`REX_FUNC`, `REX_HOOK_RAW`, `__imp__sub_`), safe hooking, finding functions, lockstep rules, overlay devices |
| [re/iso-inspection.md](re/iso-inspection.md) | Supplied ISO identity, complete disc inventory, XEX metadata, Ghidra language-selection findings and repeatable inspection |
| [re/function-index.md](re/function-index.md) | Catalog of every guest function address the host code names, hooks or calls (576), with what it is and the file |
| [re/function-index-subsystems.md](re/function-index-subsystems.md) | The same addresses grouped by subsystem/file |
| [re/function-index-globals.md](re/function-index-globals.md) | Guest data and other `0x8xxxxxxx` addresses (game data, game state, RNG, tables) |
| [re/ui-scripts-and-assets.md](re/ui-scripts-and-assets.md) | `.big` archives, APT movies, text DBs, rosters, XPR2/RX2 textures, `_mods`, and how tools and C++ patch them |
| [game/simulation-and-netplay.md](game/simulation-and-netplay.md) | Match simulation, determinism hooks, lockstep, direct-UDP netplay, overtime/3v3 rules, engine guards, threads |
| [game/frontend-and-assets.md](game/frontend-and-assets.md) | App start-up, menus, branding, accounts, chat, voice, input hook, crash reports, loose-file serving |
| [game/probes-and-diagnostics.md](game/probes-and-diagnostics.md) | Off-by-default probes and dev tools: thread/camera/score/audio probes, CPU sampler, watchpoints |
| [game/mods.md](game/mods.md) | Player mods (`<game>\mods`): files over the game's, Xenia patches (crowd / team order), mods win over branding and Utah, online off while on |
| [game/referee-announcements.md](game/referee-announcements.md) | Offline penalty calls, signals, voice, camera and replay checks |
| [game/pwhl.md](game/pwhl.md) | PWHL expansion: its engine patches (rules offline only), roster merge, save conversion |
| [game/echl.md](game/echl.md) | ECHL and NCAA Division I rosters, uniforms, roster management and online team selection |
| [game/broadcast-overlays.md](game/broadcast-overlays.md) | Classic Broadcast match overlays (scorebug, goal card, banners, intermission, videos): merge check, packs, rig |
| [game/env-vars.md](game/env-vars.md) | Every `NHL_*` environment variable the game reads, with effect and file |
| [online/client-online.md](online/client-online.md) | Game-side online stack: Xbox Live emulation, DNS redirect, tunnel client, friends, rules, Team Play/EASHL/HUT hooks, probes |
| [online/moderation.md](online/moderation.md) | Admin bans (account and hardware ID), chat and voice mutes: where each is enforced, the launcher's hardware ID and its failure modes, rollout, tables |
| [online/spectating.md](online/spectating.md) | Spectating end to end: observer role, relay stream, join at faceoff, website Watch, rink feed |
| [online/spectate-and-drop-in.md](online/spectate-and-drop-in.md) | What a player gets: Spectate and Drop In from the launcher, F1 and the game, the spectator's menu, what can't be watched |
| [online/gm-connected.md](online/gm-connected.md) | GM Connected league service (Python) and the 32-team game-side hooks |
| [renderer.md](renderer.md) | Vulkan/D3D12 command processors, ImGui overlays (F1 menu, chat, rating card), settings file, `shared/gpu/` hooks |
| [renderer-direct.md](renderer-direct.md) | Our own renderer without ReXGlue code (in development, off by default in the game): command reader, shader converter, texture unpacker, test tool |
| [servers/blaze.md](servers/blaze.md) | C# Blaze server: sign-in, matchmaking, games, reports, clubs, slots, redirector, observers |
| [servers/blaze-rust-port.md](servers/blaze-rust-port.md) | Blaze in Rust: inventory of what the server answers, TDF codec and framing, black-box harness, C# baseline, crate plan and phases |
| [servers/zamboni.md](servers/zamboni.md) | Hub for the Zamboni projects: relay (ZamboniDedicated), provider, synth |
| [servers/zamboni-hut.md](servers/zamboni-hut.md) | Hockey Ultimate Team backend (CardHouse, PostgreSQL) |
| [servers/zamboni-node.md](servers/zamboni-node.md) | `rinkside-node`, the Rust game-host agent that supervises relays |
| [servers/discord-webhook.md](servers/discord-webhook.md) | Discord webhook: every chat line and the Rust servers' events as embeds, setup, failure modes, E2E |
| [servers/matchserver.md](servers/matchserver.md) | Python match server: accounts, results/Elo, friends, chat, website, admin, Discord, tunnel, Watch |
| [servers/rust-port-benchmarks.md](servers/rust-port-benchmarks.md) | Official old-vs-new numbers for the Rust ports (match server, relay, data tools, Blaze): speed, CPU and memory, Windows and Linux |
| [servers/rust-switch.md](servers/rust-switch.md) | Switching production to the Rust servers: what changes, what carries over, what was tested (the game on the Rust servers, live C# <-> Rust slot switches), order and rollback |
| [servers/rust-linux.md](servers/rust-linux.md) | The Rust servers and tools on Linux: first Linux run of the harnesses, Windows/Linux code differences, glibc needed and the deploy build recipe |
| [launcher-and-release.md](launcher-and-release.md) | Rust launcher/setup/installer, C++ legacy tools, packs, self-update, release packaging and publishing |
| [tools/card-art.md](tools/card-art.md) | How the player card backgrounds' pictures are made (Blender scenes, flat art, packing) |
| [tools/python-tools.md](tools/python-tools.md) | The roughly 190 standalone scripts in `tools/`: what each reads and writes |
| [tools/datatools-rust.md](tools/datatools-rust.md) | `rinkside-data`: Rust ports of the data tools (same arguments, byte-identical output), the golden check, the callers to switch |
| [workflows/testing-and-rigs.md](workflows/testing-and-rigs.md) | Test rules, E2E rigs in `tools/`, scripted pad, unit tests, test env switches |
| [workflows/rig-test-plan.md](workflows/rig-test-plan.md) | Plan to make the rigs find bugs quickly and unattended: watchdogs, suite runner, determinism checks, match replay, menu monkey (rated to-do list) |
| [workflows/test-optimization-guide.md](workflows/test-optimization-guide.md) | Every way to make the tests faster, catch more and reproduce failures (studio practice mapped to this repo): context for coding the rig plan |
| [workflows/deploy-and-operations.md](workflows/deploy-and-operations.md) | Production and staging layout, blue/green deploy, Caddy, CI, runbooks |
| [existing-docs-map.md](existing-docs-map.md) | One line per pre-existing doc (`docs/`, root `.md`), its kind and which doc here replaces it |

## Where is ...

Paths are repo-relative. "Doc" is relative to `documentation/`.

### Hooking and reverse engineering

| Question or task | Doc | Code location |
|---|---|---|
| Identify the supplied ISO, locate its files, repeat the Ghidra language study | re/iso-inspection.md | `tools/re/inspect_disc.py`, `tools/ghidra/ResearchDiscLanguage.java`; retained evidence under `documentation/re/evidence/` |
| Hook a guest function and call the original | re/hooking-guide.md | `extern "C" REX_FUNC(sub_X)` calling `__imp__sub_X(ctx, base)`; templates `online/client/netplay/det_clock.cpp`, `online/client/netplay/sim_sync_jobs.cpp`, `shared/app/language.cpp` |
| Raw hook (no argument unpacking) | re/hooking-guide.md | `REX_HOOK_RAW(sub_X)` |
| Hook a kernel/XAM import | re/hooking-guide.md | `REX_HOOK_RAW(__imp__Name)`, `REX_HOOK(__imp__Name, Fn)`; `shared/input/input_block.cpp`, `online/client/netplay/netplay_hooks.cpp` |
| Implement an import the SDK lacks | re/hooking-guide.md | `REX_EXTERN(__imp__...)` in `shared/runtime/kernel_stubs.cpp` |
| Call a guest function from host code | re/hooking-guide.md | `rex::CallFrame` (`shared/app/language.cpp`, `shared/rosters/guest_roster.h` `SideFrame`) |
| Read/write guest memory | re/hooking-guide.md | `REX_LOAD_U32` / `REX_STORE_U32` (byte-swap; need `base`) |
| Who owns a given `sub_8xxxxxxx` | re/function-index.md | search the address; one hook per function |
| Hooks grouped by feature/file | re/function-index-subsystems.md | per-file lists |
| What a guest data address (`0x83xxxxxx`) is | re/function-index-globals.md | game data `83BFE99C`, game state `83C87508` |
| Add a function the scanner missed | build-and-sdk.md | `nhllegacy_functions.toml`, rerun codegen |
| Find callers / containing function of an address | re/hooking-guide.md | `tools/re/find_callers.py`, `tools/re/func_at.py`, `tools/re/find_global_refs.py` |
| Trace every kernel import | re/hooking-guide.md | `NHL_IMPORT_TRACE=1`, `shared/diagnostics/import_trace.h`, `tools/codegen/gen_import_trace.py` |
| Dump the decompressed guest image | re/hooking-guide.md | `NHL_DUMP_IMAGE=1` (`shared/app/nhllegacy_app.h`) |
| Find which function writes an address | game/probes-and-diagnostics.md | `shared/diagnostics/dev_watch.cpp`, `NHL_WATCH=<hex>` |
| Which guest threads wait where | game/probes-and-diagnostics.md | `shared/diagnostics/thread_probe.cpp`, `NHL_THREAD_PROBE=1` |
| Hot guest functions without a profiler | game/probes-and-diagnostics.md | `shared/diagnostics/cpu_sampler.cpp`, `NHL_CPU_SAMPLE` |
| Guest call chain from inside a hook | game/probes-and-diagnostics.md | `nhl::dev::GuestCallers`, `LogGuestStackHere` in `shared/media/vp6_hooks.cpp` |
| Front-end ActionScript `trace()` lines | game/probes-and-diagnostics.md | `NHL_APT_TRACE=1`, `shared/frontend/apt_trace.cpp` |
| Crash reports from players | game/probes-and-diagnostics.md | `shared/diagnostics/crash_report.cpp`, `logs/crash_<UTC>.txt` |
| What is generated code and why not to edit it | build-and-sdk.md | `generated/default/*.cpp` (made by `rexglue codegen`, not tracked) |

### Simulation, lockstep and rules

| Question or task | Doc | Code location |
|---|---|---|
| What must never change in the simulation | re/hooking-guide.md, game/simulation-and-netplay.md | sections on lockstep rules; Sim vs UI tag in the hook tables |
| Sync records, milestones, digests (what they are) | game/simulation-and-netplay.md | section 1.1; `online/client/diagnostics/desync_trace.cpp`, `online/client/diagnostics/probe_digest.cpp` |
| Sync-check with 3+ players (no lobby-wide rewind) | online/client-online.md | `online/client/netplay/sync_vote.cpp`; relay side `online/zamboni/ZamboniDedicated/SyncVote.cs` |
| November 25 player desync reports and departure-related relay fix | online/desync-investigation-2026-11-25.md | Evidence, reproduction commands, verification limits; `tools/tests/test_sync_departures.ps1` |
| Per-tick state digest to compare two copies | game/simulation-and-netplay.md | `NHL_PROBE=1`, `probe_digest_<pid>.csv`, `tools/analysis/digest_compare.py` |
| RNG seeding for deterministic play | game/simulation-and-netplay.md | `online/client/netplay/sim_rng.cpp`, `online/client/netplay/netplay_hooks.cpp` (`sub_82775F68`) |
| Deterministic clock | game/simulation-and-netplay.md | `online/client/netplay/det_clock.cpp`, `NHL_DET_TICKCLOCK` |
| EA::Jobs run on the sim thread | game/simulation-and-netplay.md | `online/client/netplay/sim_sync_jobs.cpp`, `NHL_DET_SYNCJOBS` |
| Camera gating / camera lock | game/simulation-and-netplay.md | `online/client/netplay/sim_camera_gate.cpp`, `shared/gameplay/camera_director_lock.cpp` |
| Direct two-PC UDP lockstep (old dev transport) | game/simulation-and-netplay.md | `online/client/netplay/netplay.cpp`, `online/client/netplay/netplay_hooks.cpp`, `NHL_NETPLAY` |
| Overtime 3 on 3 and EASHL 3 on 3 penalty logic | game/simulation-and-netplay.md | `shared/gameplay/overtime.cpp` |
| What `NHL_3V3` does | online/client-online.md | `online/client/match/three_on_three.cpp` (`1` forces 3 on 3 in any mode, dev); `NHL_3V3_TRACE` etc. in game/env-vars.md |
| PlayStation button icons when a PlayStation controller is plugged in | game/frontend-and-assets.md | `shared/input/ps_buttons.cpp`, `shared/frontend/branding_assets.cpp` (`PlayStationButton`), `tools/content/ps_button_art.py` |
| Where Team Play lobby positions are placed/checked | online/client-online.md | `online/client/lobby/lobby_positions.cpp` (`OnAptTrace`, `Place`, `sub_8313D6F0`); `NHL_LOBBY_POSITIONS=0` disables |
| How the game knows its mode (Versus/Team Play/Club) | online/client-online.md | `online/client/match/match_rules.cpp` `UpdateMatchRules`; `OSDK_gameMode` attribute |
| OTP Club Rules forced per lobby session | online/client-online.md | `online/client/match/match_rules.cpp` `SetOwnClubRules`; `online/client/lobby/session_settings.cpp` |
| EASHL fights need both players' Y | online/client-online.md | `online/client/match/fight_rules.cpp` (`sub_833C7BA0`) |
| Allocator crash guard / lock-free freelist | game/simulation-and-netplay.md | `shared/runtime/heap_guard.cpp`, `shared/runtime/freelist_lock.cpp` |
| Frame pacing, FPS cap | game/simulation-and-netplay.md | `shared/performance/frame_pacing.cpp` |
| Hockey Shop / Be A Pro unlock-all | game/simulation-and-netplay.md | `shared/gameplay/pro_unlocks.cpp` |
| Scripted controller for unattended tests | workflows/testing-and-rigs.md | `shared/diagnostics/dev_pad.cpp` (`NHL_DEV_PAD`; header comment lists commands) |

### Online client, servers and protocols

| Question or task | Doc | Code location |
|---|---|---|
| How an online match comes about | architecture.md | "how an online match comes about" section |
| Taskbar flash when a match is found / loading | online/client-online.md | `online/client/match/attention.cpp`, `nhl::online::OnAssetOpen` |
| Turn online on / which server | online/client-online.md | `online/client/network/online.cpp` `Cfg()`; `NHL_ONLINE`, `server.txt` |
| Every `*.ea.com` name redirected to our server | online/client-online.md | `online/client/network/xnet.cpp` hook `__imp__NetDll_XNetDnsLookup` |
| Fake Xbox Live sign-in state | online/client-online.md | `online/client/network/xnet.cpp` `XamUserGetSigninState`, `XNetLogon*` |
| UDP tunnel client (relay of peer traffic) | online/client-online.md | `online.cpp` `JoinTunnel`, `TunnelSend`, `online/client/network/datagrams.cpp` `TunnelReceive` |
| Direct player-to-player path (peer hosted when faster), tunnel fallback | online/client-online.md "Direct path"; servers/blaze.md `PeerWhenFaster`, `PeerOnlyOutsideNorthAmerica` ("Players' regions") | `online/client/network/direct_path.cpp`, `Tunnel.peer_probe` (`matchserver.py`, Rust `tunnel.rs`), `GameManager.PeerIfFaster` |
| Which games play on a game server (every online mode by default) | servers/blaze.md `VersusOnGameServer` | `GameManager.OnGameServer`, `ServerGame.CreateAsync` (peer-host fallback) |
| UDP tunnel server and packet format | servers/matchserver.md | `online/matchserver/matchserver.py` `Tunnel`, `TUNNEL_MAGIC` (`NHLT`, UDP 47801) |
| Friends and invites in the game | online/client-online.md | `online/client/social/friends_invites.cpp` `FriendList`, `SendInvite`, `AcceptGameInvite` |
| "Update your game" refusal text | online/client-online.md | `online/client/network/version_refusal.cpp` |
| Roster version check / online roster | online/client-online.md | `online/client/match/roster_sync.cpp` `sub_831E74F8`, `UseOnlineRoster` |
| HUT game-side tweaks (coins-only store, goalie) | online/client-online.md | `online/client/hut/hut_store.cpp`, `online/client/hut/hut_goalie.cpp` |
| HUT server (cards, packs, auction) | servers/zamboni-hut.md | `online/zamboni/ZamboniUltimateTeam`, `online/blazeserver/UltimateTeamHost.cs` |
| Blaze wire format (TDF, Fire frame) | servers/blaze-rust-port.md | `online/rust/crates/blaze-proto` (`tdf.rs`, `frame.rs`), golden fixtures in `fixtures/` |
| Blaze black-box checks and benchmark | workflows/testing-and-rigs.md "Blaze harness" | `online/rust/crates/blaze-harness` |
| Blaze sign-in (`xboxLogin`) | servers/blaze.md | `online/blazeserver/Components/Blaze/AuthenticationComponent.cs` |
| Redirector (port 42124) and slot choice | servers/blaze.md | `RedirectorComponent.cs`, `Slots.cs` `Slots.RedirectTarget` |
| Every Blaze server config key | servers/blaze.md | `online/blazeserver/ZamboniConfig.cs`, `zamboni-config.yml` |
| Matchmaking and game lifecycle | servers/blaze.md | `Components/Blaze/GameManager.cs`, `ServerGame.cs` |
| Topology (PeerHosted/Relayed/Dedicated) | servers/blaze.md | `GameManager.TopologyFor`, `ZamboniConfig.ZamboniTopology` |
| Game reports, forfeits, result forwarding | servers/blaze.md | `GameReportingComponent.cs`, `ResultForwarder.cs`, `ResultQueue.cs` |
| Leaderboards by week, month and all time; the leaders' glowing names | servers/blaze.md ("By period"), servers/matchserver.md ("Leaders"), game/frontend-and-assets.md section 9 | `online/rust/crates/blazeserver/src/components/stats.rs`, `online/rust/crates/matchserver/src/leaders.rs`, `online/client/lobby/lobby_pictures.cpp` (`DrawLeader`) |
| EASHL clubs | servers/blaze.md | `Clubs.cs`, `Components/Blaze/ClubsComponent.cs` |
| Relay tick loop and combined inputs | servers/zamboni.md | `online/zamboni/ZamboniDedicated/Dedicated.cs` `Tick`, `BuildAndSendCombinedInputs` |
| Relay lag / dropout kick rules | servers/zamboni.md | `Dedicated.CheckLaggingPlayers` |
| Starting a relay per game | servers/zamboni.md | `ZamboniGameServerProvider/GameServerProvider.cs`; Rust alternative servers/zamboni-node.md |
| Run relays on another host | servers/zamboni-node.md | `online/rust/crates/node`, `documentation/servers/orchestrator-design.md` |
| Add a match server route | servers/matchserver.md | `online/matchserver/matchserver.py` `Handler._dispatch` (one if/elif chain); document it in the module docstring |
| Accounts, sessions, tickets, Elo | servers/matchserver.md | `matchserver.py` `Accounts`, `Records` |
| Match server DB schema | servers/matchserver.md | "Database schema" section; `Accounts.__init__`, `Records.__init__` |
| Website and admin dashboard | servers/matchserver.md | `online/matchserver/web/index.html`, `web/admin.html`, `AdminDashboard` |
| Ban, hardware ban, chat / voice mute | online/moderation.md | `Moderation` (`online/matchserver/matchserver.py`, Rust `moderation.rs`), Blaze `Presence.cs` / `MessagingComponent.cs`, `Tunnel.voice_muted` |
| Hardware ID the launcher sends | online/moderation.md | `launcher/core/src/hwid.rs` (`X-RinkSide-Hwid`), example `hwid` |
| Discord sign-in and bot | servers/matchserver.md | `DiscordAuth`, `discordbot.py` |
| Discord bugs/suggestions channels -> GitHub issues | servers/matchserver.md | `IssueBot` in `discordbot.py`, `issuebot.rs` (`rinkside-bot --issues-only`), `issuebot_rig.py` |
| Update-ready gate and restart countdown | servers/matchserver.md | `ReleaseGate`, `RestartWarning`; route `GET /api/release` |
| Where the update notice is drawn | renderer.md | `online/client/ui/nhl_chat_overlay.cpp` `DrawUpdateNotice` (text from `nhl::chat::UpdateNotice`) |
| Split api/tunnel deployment | servers/matchserver.md | `online/matchserver/tunnelsplit.py` |
| Telemetry and relay tick logs | servers/matchserver.md | `telemetry.py`, `ticklogs.py`; relay side `Telemetry/` in ZamboniDedicated |

### Spectating and GM Connected

| Question or task | Doc | Code location |
|---|---|---|
| Is the observer role on | online/spectating.md | `online/client/spectating/observer_session.cpp` `nhl::observer::On()` |
| Observer stream (relay to client) | online/spectating.md | `online/client/spectating/observer_feed.cpp`; relay `online/zamboni/ZamboniDedicated/ObserverStream.cs` |
| Mid-match join at the latest faceoff | online/spectating.md | `online/client/spectating/observer_join.cpp`, `online/client/spectating/c1.h`, `c1_capture.cpp` |
| Spectator camera presets | online/spectating.md | `online/client/spectating/observer_camera.cpp` |
| Website Watch button into the game | online/spectating.md | `online/client/spectating/spectate_remote.cpp`, `online/matchserver/spectate.py` |
| Live rink feed (2D) | online/spectating.md | `online/client/spectating/rink_feed.cpp`, `spectate.py` `RinkFeed` |
| Spectator tickets, caps, `RSOBS` attributes | online/spectating.md | `online/blazeserver/Observers.cs`, `GameManager.cs` `Spectate` |
| Run a rig with a third observer copy | workflows/testing-and-rigs.md | `tools/e2e/otp_match.ps1 -Observer` |
| GM Connected request entry and routes | online/gm-connected.md | `online/matchserver/gmconnected.py` `GmConnected.handle`, `route` |
| 32-team league (game side) | online/gm-connected.md | `online/client/gm-connected/gmc32.cpp`, generated `gmc32_patched.gen.cpp`, `tools/codegen/gmc32_gen.py` |
| GM Connected port 80 redirect | online/gm-connected.md | `online/client/gm-connected/league_transport.cpp` `LeagueTarget`; Caddy `:80` site in workflows/deploy-and-operations.md |

### Front end, assets, renderer

| Question or task | Doc | Code location |
|---|---|---|
| App start-up, cvars, overlay mount | game/frontend-and-assets.md | `shared/app/nhllegacy_app.h` `NhllegacyApp::OnPreSetup`, `OnPostSetup`, `LaunchModule` |
| Player mods (`<game>\mods`, Xenia patches, online off with mods) | game/mods.md | `offline/mods/mods.cpp`, `tools/e2e/mods_check.ps1` |
| Match overlays' look (scorebug, goal card, call banners, intermission) | game/broadcast-overlays.md | `tools/content/broadcast_merge.py`, `tools/e2e/broadcast_check.ps1` |
| Jerseys from the community "360" pack (Hometown Remix kept) | tools/python-tools.md | `tools/content/jersey_pack.py`, `tools/e2e/jersey_pack_check.ps1` |
| How loose files reach the guest (`_compiled`, `_mods`) | re/hooking-guide.md, re/ui-scripts-and-assets.md | `shared/filesystem/union_device.cpp`, `shared/filesystem/loose_tree_device.cpp` |
| Replace EA logos with RinkSide branding | game/frontend-and-assets.md | `shared/frontend/branding_assets.cpp` `kSlots`, `PatchArenaTextures` |
| Change a menu movie at launch | re/ui-scripts-and-assets.md | `With...` functions in `shared/frontend/branding_assets.cpp`, `shared/frontend/menu_speed_assets.inc` |
| Change a menu movie permanently (shipped) | re/ui-scripts-and-assets.md | `tools/content/ui_patch.py` `PATCHES` |
| Read APT bytecode of a movie | re/ui-scripts-and-assets.md | `tools/re/apt_disasm.py` |
| Unpack/replace `.big` entries | re/ui-scripts-and-assets.md | `tools/content/ui_patch.py` `big_entries`, `big_replace`; C++ `Parse`, `Repack` |
| Add or change a UI text | re/ui-scripts-and-assets.md | `tools/content/spectate_texts.py` `TEXTS`; `tools/content/roster_default.py` `write_names` |
| Build the default roster | re/ui-scripts-and-assets.md | `tools/content/roster_default.py` |
| Ship a community roster update (in-game roster save) | tools/python-tools.md | `tools/content/roster_update.py`, `tools/tests/test_roster_update.ps1` |
| Roster/picture pack format and apply | launcher-and-release.md | `launcher/core/src/packs.rs`, `tools/content/roster_pack.py` |
| Player account, token, friends in the game | game/frontend-and-assets.md | `online/client/profile/account.cpp` |
| Text chat / voice chat | game/frontend-and-assets.md | `online/client/social/chat.cpp`, `online/client/social/chat_hooks.cpp`; `online/client/social/voice.cpp` |
| Vote kick (Online Team Play) | game/frontend-and-assets.md, servers/blaze.md | `online/client/match/vote_kick.cpp`; `online/blazeserver/Components/Blaze/VoteKick.cs`; relay `Dedicated.KickByVote` |
| Waiting list (who has not skipped a cutscene / resumed) | game/frontend-and-assets.md | `online/client/match/waiting_players.cpp`; fed from `online/client/netplay/story_barrier.cpp`; drawn in `online/client/ui/nhl_chat_overlay.cpp` |
| Away from the controller in an online match: a loss and out | servers/blaze.md | `online/client/match/afk_kick.cpp`; Rust `components/afk_kick.rs` |
| Forfeit (team games) | game/frontend-and-assets.md, servers/blaze.md | `online/client/match/forfeit.cpp`; Rust `components/forfeit_vote.rs`; stats `eashl_stats.rs` |
| Pad input hook (overlay block, netplay/dev priority) | game/frontend-and-assets.md | `shared/input/input_block.cpp` `NhlXamInputGetState` |
| Advanced controller settings (stick curves, remap, rumble, extra pads) | game/frontend-and-assets.md | `shared/input/pad_tuning.h`; launcher Settings > Controller |
| Which renderer is used | renderer.md | `OnPreSetup` (`NHL_VK_BACKEND`, `NHL_VK_BACKEND_OFF`) |
| Per-draw / per-present hooks | renderer.md | `shared/renderer/core/nhl_vk_backend.cpp` `IssueDraw`, `IssueSwap` |
| F1 menu (settings UI) | renderer.md | `shared/renderer/core/nhl_overlay.cpp` `NhlEnhancementsDialog`; look in `rinkside_style.h` |
| Persisted settings (`nhl_enhancements.ini`) | renderer.md | `shared/renderer/core/nhl_settings.h` |
| Chat box, voice pills, update notice | renderer.md | `online/client/ui/nhl_chat_overlay.cpp` |
| Name colors a player picks (rank, leaderboard, role) | servers/matchserver.md ("Name colors"), renderer.md, launcher-and-release.md | `online/rust/crates/matchserver/src/name_color.rs`; F1 `online/client/ui/nhl_name_colors.cpp`; launcher `poll_banners`, `renderNameColors` |
| Player card backgrounds ("banners"): art, random unlocks every 5 EASHL games | renderer.md, servers/matchserver.md, launcher-and-release.md | `online/client/ui/nhl_scorer_backgrounds.cpp`, `nhl_card_art.cpp`; the pictures `shared/assets/card-art/`; `card_bg.rs`; launcher `poll_banners` |
| Post-game rating card | renderer.md | `online/client/ui/nhl_rating_card.cpp`, its picture `nhl_rank_card.cpp` |
| EASHL scorer banner ("SCORED BY") | renderer.md | `online/client/match/scorer_banner.cpp`, `online/client/ui/nhl_scorer_banner.cpp`, the card `nhl_scorer_card.cpp` |
| Goal camera hold (time before the celebration close-up) | renderer.md, game/simulation-and-netplay.md 7.1a | `online/client/match/goal_camera.cpp` |
| Hotkeys (F1, F2, F6, F7, F11) | renderer.md | "Hotkeys" section |
| High-cut / plume experiments | renderer.md | `shared/gpu/hooks/plume_present.cpp`, `shared/gpu/spirv/` (env-gated, off by default) |
| Which env var does X | game/env-vars.md | by section; names read via `std::getenv` |

### Build, launcher, release, deploy, tests

| Question or task | Doc | Code location |
|---|---|---|
| First-time build order | build-and-sdk.md | `documentation/bootstrap.md`, `tools/build/setup_sdk.ps1` |
| SDK pin and patches | build-and-sdk.md | `tools/build/setup_sdk.ps1` (`$Pin`, `$patches`), `sdk/*.patch` |
| Discord Rich Presence | game/frontend-and-assets.md section 7.1 | `online/client/social/discord_presence.cpp`, `/api/discord/app` |
| 1080p render (1.5x scale) | renderer.md section 3.1 | `tools/sdk/rexglue-vk-resolution-scale-1-5x.patch`, `tools/sdk/shaders-1_5x/`, key `render_1080p` |
| Add an SDK change | build-and-sdk.md | new `tools/sdk/rexglue-<name>.patch`, append to `$patches` |
| Build the game | build-and-sdk.md | `tools/build/_game_ffx_build.bat`, `tools/build/_build_vk_opt.bat` |
| Add a source file to the build | build-and-sdk.md | `CMakeLists.txt` `NHLLEGACY_SOURCES` |
| Codegen config | build-and-sdk.md | `nhllegacy_manifest.toml` |
| Build caches and junction view | build-and-sdk.md | `tools/build/build_view.ps1`, `tools/build/_env.bat` |
| Launcher settings file | launcher-and-release.md | `launcher/core/src/config.rs` (`launcher.json`) |
| Env vars the launcher gives the game | launcher-and-release.md | `launcher/core/src/launch.rs` `game_env`; `launcher/app/src/app.rs` `App::start_game` |
| Enhanced graphics switch (ice, crowd, light, jerseys) | launcher-and-release.md | `launcher/core/src/graphics_mod.rs`, `graphics_mod/recipes.rs` |
| Launcher self-update | launcher-and-release.md | `launcher/core/src/updater.rs` `run_update` |
| Installer from a disc image | launcher-and-release.md | `launcher/builder/src/install.rs`, `xdvdfs.rs` |
| The player's setup download | launcher-and-release.md | `launcher/setup/` |
| Linux (Proton/Wine) launch | launcher-and-release.md | `launcher/core/src/runner.rs` |
| How releases are published | workflows/deploy-and-operations.md, launcher-and-release.md | `tools/release/release.ps1`, `.github/workflows/release.yml`, `tools/deploy/publish_update.ps1` |
| Package a release zip | launcher-and-release.md | `tools/release/package_online.ps1` |
| Publish rosters and pictures | workflows/deploy-and-operations.md | `tools/deploy/publish_rosters.ps1` |
| Staging release / deploy | workflows/deploy-and-operations.md | `tools/release/stage.ps1`, `tools/deploy/staging/`, `.github/workflows/deploy-staging.yml` |
| Change a Caddy setting | workflows/deploy-and-operations.md | section 1.5; written by `tools/deploy/setup.sh` (staging: `tools/deploy/staging/`) |
| Blue/green Blaze deploy and rollback | workflows/deploy-and-operations.md | `tools/deploy/blaze_deploy.sh`; Blaze side `Slots.cs` |
| Production layout, ports, units | workflows/deploy-and-operations.md | section 1; `tools/deploy/setup.sh` |
| Warn players before a restart | workflows/deploy-and-operations.md | `matchserver.py --announce-restart N` |
| Logs on the server | workflows/deploy-and-operations.md | section 9.2 |
| CI | workflows/deploy-and-operations.md | `.github/workflows/ci.yml`, `ci-linux.yml` |
| Run a two-copy online match rig | workflows/testing-and-rigs.md | `tools/e2e/otp_match.ps1`, `tools/e2e/online_test.ps1` |
| Check or benchmark a match server (Python or the Rust port) from outside | workflows/testing-and-rigs.md "Match server harness" | `online/rust/crates/match-harness`: `rinkside-match-harness conformance` / `bench` / `compare` |
| Run unit tests | workflows/testing-and-rigs.md | `python -m unittest discover -s online/matchserver -v`; `cargo test --release --workspace -q` in `online/rust`; `tools/test_*.ps1` |
| Pass/fail of rig runs | workflows/testing-and-rigs.md | `tools/analysis/rig_report.py` |
| Find a helper script in `tools/` | tools/python-tools.md | "Where is" table |
| Run a data tool in Rust, or check the Rust ports against Python | tools/datatools-rust.md | `rinkside-data <tool> ...`; `datatools-golden` (report in `out/datatools-golden/<date>/`) |
| Which older doc is still true | existing-docs-map.md | CURRENT / DESIGN / HISTORY |

## Glossary

| Term | Meaning (see) |
|---|---|
| Guest / host | Guest = the recompiled game code; host = RinkSide's native x86-64 code ([re/hooking-guide.md](re/hooking-guide.md)) |
| `sub_XXXXXXXX` | A recompiled guest function named by its Xbox 360 address ([re/function-index.md](re/function-index.md)) |
| Hook | A host definition that replaces/wraps a guest function; the original is `__imp__sub_XXXXXXXX` ([re/hooking-guide.md](re/hooking-guide.md)) |
| ReXGlue SDK | Xenia-derived runtime and codegen RinkSide builds on, pinned and patched ([build-and-sdk.md](build-and-sdk.md)) |
| Codegen / `generated/` | `rexglue codegen` output, the recompiled game as C++; never edit ([build-and-sdk.md](build-and-sdk.md)) |
| Lockstep | Every copy simulates the whole match from the same input stream; hooks in the sim must stay deterministic ([game/simulation-and-netplay.md](game/simulation-and-netplay.md)) |
| Sim thread / A tick | The "NHL Sim Thread"; sim modules run in alternating phases, "A tick" being one of them ([game/simulation-and-netplay.md](game/simulation-and-netplay.md)) |
| Sync record / sync-check | Periodic 12-byte state record the copies compare to detect desync ([game/simulation-and-netplay.md](game/simulation-and-netplay.md), [online/client-online.md](online/client-online.md)) |
| Desync | Copies' state diverged; counted and handled by rewind or relay vote |
| Milestone | The game's own checkpoint blob taken per stoppage and restored at faceoffs ([game/simulation-and-netplay.md](game/simulation-and-netplay.md)) |
| Digest | Per-tick hash of sim state written by `NHL_PROBE` for comparing copies ([game/probes-and-diagnostics.md](game/probes-and-diagnostics.md)) |
| C1 / SNAP | Faceoff checkpoint capture used for mid-match spectator join ([online/spectating.md](online/spectating.md)) |
| NetGameDist / DirtySDK | The game's own EA netcode layers (inputs over Blaze/relay or tunnel) ([online/client-online.md](online/client-online.md)) |
| Blaze | EA's online protocol and RinkSide's C# server for it ([servers/blaze.md](servers/blaze.md)) |
| Redirector | Blaze process on port 42124 telling the game which slot to connect to ([servers/blaze.md](servers/blaze.md)) |
| Slot (blue/green) | One of two Blaze instances (`a`/`b`); deploys drain the old slot so matches are not ended ([workflows/deploy-and-operations.md](workflows/deploy-and-operations.md)) |
| Drain | Old slot refuses new games and stays up until its games finish ([servers/blaze.md](servers/blaze.md)) |
| Zamboni | The vendored (ZamboniDevelopment) C# projects: relay, provider, synth, HUT ([servers/zamboni.md](servers/zamboni.md)) |
| Relay / dedicated game server | `ZamboniDedicated`, per-match UDP server at 30 Hz that forwards combined inputs ([servers/zamboni.md](servers/zamboni.md)) |
| Provider | Server that starts one relay per game ([servers/zamboni.md](servers/zamboni.md)) |
| Node (`rinkside-node`) | Rust agent that supervises relays on a game host ([servers/zamboni-node.md](servers/zamboni-node.md)) |
| Topology | PeerHosted, Relayed or Dedicated game hosting mode ([servers/blaze.md](servers/blaze.md)) |
| Direct path | A second UDP socket per game that pings and, in a peer-hosted match, carries game traffic straight to the other player while it is up and faster than the tunnel ([online/client-online.md](online/client-online.md)) |
| Tunnel | UDP service on the match server (port 47801, `NHLT` packets, virtual 10.66/16 addresses) carrying peer traffic and voice ([servers/matchserver.md](servers/matchserver.md)) |
| Match server | Python web/API server: accounts, results, Elo, friends, website, tunnel ([servers/matchserver.md](servers/matchserver.md)) |
| Ticket | Short-lived credential the game presents to Blaze/league service, issued by the match server ([servers/matchserver.md](servers/matchserver.md)) |
| XUID | Xbox user id; derived from the lowercased name by FNV-1a (`xuid_for`) ([servers/matchserver.md](servers/matchserver.md)) |
| OTP | Online Team Play (game mode 3); "OTP Club Rules" is its rules setting ([online/client-online.md](online/client-online.md)) |
| EASHL | EA Sports Hockey League: clubs mode (Drop-In, Club, Lobby), mode 5 Club ([online/client-online.md](online/client-online.md), [servers/blaze.md](servers/blaze.md)) |
| HUT | Hockey Ultimate Team, served by `CardHouseComponent` ([servers/zamboni-hut.md](servers/zamboni-hut.md)) |
| GM Connected | Online franchise/league mode with RinkSide's own league service ([online/gm-connected.md](online/gm-connected.md)) |
| Observer / spectator | A game copy that joins as an '@' member and replays a match from the relay stream ([online/spectating.md](online/spectating.md)) |
| Watch | Website button that makes a player's game spectate a live match ([online/spectating.md](online/spectating.md)) |
| Rink feed | Live 2D rink data posted to the website ([online/spectating.md](online/spectating.md)) |
| APT | The Flash-like ActionScript movie format of the front end menus ([re/ui-scripts-and-assets.md](re/ui-scripts-and-assets.md)) |
| `.big` | EA BIGF archive (RefPack-compressed entries) holding menu movies/textures ([re/ui-scripts-and-assets.md](re/ui-scripts-and-assets.md)) |
| `_compiled` / `_mods` / generated | Game data folder, tool-made overlay folder, and launch-time generated overlay, served through the loose-file device ([re/hooking-guide.md](re/hooking-guide.md)) |
| Loose-file device | `shared/filesystem/union_device.*`, `shared/filesystem/loose_tree_device.*`: overlay of loose files on `cache:` ([re/hooking-guide.md](re/hooking-guide.md)) |
| XPR2 / RX2 | Xbox 360 texture container / RinkSide's 3D texture format ([re/ui-scripts-and-assets.md](re/ui-scripts-and-assets.md)) |
| `.nhlpack` | Roster pack file (magic `NHLRPAK1`) applied by the launcher ([launcher-and-release.md](launcher-and-release.md)) |
| Probe | Off-by-default diagnostic hook switched on by an `NHL_*` variable ([game/probes-and-diagnostics.md](game/probes-and-diagnostics.md)) |
| `NHL_*` | Environment variables read once at start ([game/env-vars.md](game/env-vars.md)) |
| Overlay / F1 menu | ImGui UI drawn over the game ([renderer.md](renderer.md)) |
| High-cut / plume | Env-gated experimental renderer paths ([renderer.md](renderer.md)) |
| Rig | A script in `tools/` that boots game copies against local servers for end-to-end tests ([workflows/testing-and-rigs.md](workflows/testing-and-rigs.md)) |
| Dev pad | Scripted controller (`NHL_DEV_PAD`) for unattended runs ([workflows/testing-and-rigs.md](workflows/testing-and-rigs.md)) |
| Staging | Docker Compose VPS at `rinksidestaging.customrl.dev` for dev accounts ([workflows/deploy-and-operations.md](workflows/deploy-and-operations.md)) |
| Production | One Linux VM under systemd; read-only for agents unless the user says otherwise ([workflows/deploy-and-operations.md](workflows/deploy-and-operations.md)) |
| Caddy | Reverse proxy and TLS in front of the match server and update files ([workflows/deploy-and-operations.md](workflows/deploy-and-operations.md)) |
| Setup / launcher / builder | Rust programs: the one download, the player app, the disc-image installer ([launcher-and-release.md](launcher-and-release.md)) |
