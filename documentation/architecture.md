# RinkSide architecture: the whole system on one page

RinkSide is a static recompilation of EA's NHL Legacy (Xbox 360, PowerPC) into a native x86-64
Windows program, built on the ReXGlue SDK (a Xenia-derived runtime). On top of that port sit
RinkSide's own host-side patches ("hooks" that replace or wrap recompiled game functions), a Vulkan
renderer subclass with an in-game overlay, a re-implementation of Xbox Live just far enough for the
game's own EA Blaze online mode, and a set of servers (Blaze, game relays, a Python match server)
plus a launcher and release pipeline. This file says what each top-level folder is, how the
programs talk to each other, how an online match comes about, and what threads and files the game
process has. Build details are in [build-and-sdk.md](build-and-sdk.md). The index of all docs is
[README.md](README.md).

Terms used everywhere: **guest** = the Xbox 360 program (recompiled PowerPC code, guest addresses
such as `0x82A392B0`, functions named `sub_XXXXXXXX` after their guest address); **host** = the
Windows x86-64 process; **SDK** = the ReXGlue SDK (source pinned and patched under `tools/sdk/`);
**cvar** = an SDK configuration variable (`REXCVAR_*`).

## Where is ...

| Concept or task | File or folder, symbol |
|---|---|
| App entry point (the host `main`) | `shared/app/main.cpp` (`REX_DEFINE_APP(nhllegacy, NhllegacyApp::Create)`) |
| App lifecycle hooks (cvars, VFS mount, overlay, exit) | `shared/app/nhllegacy_app.h`: `NhllegacyApp::OnPreSetup`, `OnConfigurePaths`, `OnPreLaunchModule`, `OnPostSetup`, `OnCreateDialogs`, `LaunchModule`, `OnShutdown` |
| Which sources are compiled in | `CMakeLists.txt` (`NHLLEGACY_SOURCES`, then the `if(NHLLEGACY_VULKAN_BACKEND)` block) |
| Recompiled game code (do not edit) | `generated/default/nhllegacy_recomp.*.cpp`, `nhllegacy_init.h`, `nhllegacy_register.cpp`; not tracked, made by `rexglue codegen` |
| Codegen config (XEX path, setjmp/longjmp) | `nhllegacy_manifest.toml` |
| Hand-added guest functions the scanner missed | `nhllegacy_functions.toml` (327 `0x... = { name = "sub_..." }` entries) |
| Override one guest function | `extern "C" REX_FUNC(sub_XXXXXXXX)` calling `__imp__sub_XXXXXXXX` for the original, or `REX_HOOK_RAW(sub_XXXXXXXX)`; see [re/hooking-guide.md](re/hooking-guide.md) |
| Override a guest kernel import (Xbox Live, input, network) | `REX_EXTERN(__imp__Xxx)` in `online/client/network/live_imports.cpp`, `shared/runtime/kernel_stubs.cpp`; `REX_HOOK(__imp__Xxx, Fn)` in `shared/input/input_block.cpp` (`__imp__XamInputGetState`) and `online/client/netplay/netplay_hooks.cpp` |
| Xbox Live emulation, Blaze sign-in, tunnel client | [Client source map](../online/client/README.md), `online/client/network/online.h` |
| Lockstep netplay (2 PCs, no servers) | `online/client/netplay/netplay.cpp`, `online/client/netplay/netplay_hooks.cpp` (`NHL_NETPLAY`) |
| Spectating / observer client | `online/client/observer*.cpp`, `online/client/spectating/c1_capture.cpp`, `online/client/spectating/spectate_ui.cpp`; see [online/spectating.md](online/spectating.md) |
| Vulkan renderer subclass | `shared/renderer/core/nhl_vk_backend.cpp` (`NhlVkGraphicsSystem`, `NhlVkCommandProcessor`) |
| In-game F1 menu / overlay | `shared/renderer/core/nhl_overlay.cpp`, `shared/renderer/core/rinkside_style.h` |
| Persisted overlay settings | `shared/renderer/core/nhl_settings.h` -> `nhl_enhancements.ini` beside the exe |
| Loose-file overlay on `cache:` | `shared/filesystem/union_device.cpp`, `shared/filesystem/loose_tree_device.cpp` |
| Blaze server (C#) | `online/blazeserver/` (`Program.cs`, `ZamboniConfig.cs`, `Components/`) |
| Game relay and provider (C#) | `online/zamboni/ZamboniDedicated`, `online/zamboni/ZamboniGameServerProvider` |
| Match server (Python, accounts/stats/tunnel/web) | `online/matchserver/matchserver.py` (protocol listed in its module docstring) |
| Launcher, setup, installer (Rust, shipped) | `launcher/` (`core`, `app`, `setup`, `builder`) |
| Game host agent that runs relays (Rust) | `online/rust/crates/node` (`rinkside-node`); design in `documentation/servers/orchestrator-design.md` |
| Release packaging and publishing | `tools/release/package_online.ps1`, `tools/release/release.ps1`, `tools/deploy/publish_update.ps1` |
| Server deployment (VM, slots, staging) | `tools/deploy/` (`setup.sh`, `blaze_deploy.sh`, `staging/`) |
| Build scripts, SDK setup | `scripts/_*.bat`, `tools/build/setup_sdk.ps1`; see [build-and-sdk.md](build-and-sdk.md) |
| Test rigs and bench scripts | `scripts/*.ps1`, `tools/test_*`; see [workflows/testing-and-rigs.md](workflows/testing-and-rigs.md) |
| Where a setting lives (INI, env, launcher JSON) | [Configuration and user data](#configuration-and-user-data-locations) below |
| Which docs are current vs historical | [existing-docs-map.md](existing-docs-map.md) |

## The pieces and how they talk

```
 PLAYER PC (Windows, or Linux through Proton/wine)
 +--------------------------------------------------------------+
 |  RinkSide.exe  (launcher, Rust/Tauri)                        |
 |     |  HTTPS: login, game ticket, roster/art packs, updates  |
 |     |  starts game with env NHL_* and --user_data_root       |
 |     v                                                        |
 |  nhllegacy.exe  (host = ReXGlue runtime DLL + recompiled     |
 |     game + C++ hooks + shared/renderer/ Vulkan + overlay)          |
 +-----|-----------|----------------------|---------------------+
       | HTTPS     | TCP 42124 -> 16767/8 | UDP 47801
       | (account, | (Blaze redirector,   | (game tunnel: peer
       |  chat,    |  Blaze core;         |  traffic, voice,
       |  presence)|  TDF)                |  HELLO with ticket)
       v           v                      v
 +-------------------------------------------------------------+
 |  PRODUCTION VM (systemd, /opt/nhl) or STAGING (Docker)      |
 |  matchserver.py  <---- HTTP + X-Server-Key ---- blazeserver |
 |   :8470 api / UDP 47801 tunnel                  (slots a, b)|
 |        ^                                         |   ^      |
 |        | results, forfeits, presence, telemetry  |   |      |
 |        +-----------------------------------------+   |      |
 |                         ZProtocol v3 (TCP 3737 / 3939)|      |
 |                                     or NodeLink 3940  |      |
 |                                                       v      |
 |             ZamboniDedicated relays (UDP 17600-17999),       |
 |             in-process in Blaze, or per match under          |
 |             rinkside-node (Rust)                             |
 +-------------------------------------------------------------+
```

| Link | Transport and port | Who talks | Where in code |
|---|---|---|---|
| Launcher <-> match server | HTTPS (reverse proxy) to HTTP `8470`; bearer token | Rust launcher | `launcher/core/src/http.rs`, `config.rs` (`DEFAULT_SERVER`), `launcher/app/src/app.rs` (`start_game`) |
| Game <-> match server (HTTP) | WinHTTP, one shared session | friends, chat, name tags, live score, crash reports, desync traces, spectate poll | `online/client/profile/account.cpp`, `online/client/social/chat.cpp`, `online/client/profile/name_tags.cpp`, `online/client/match/live_score.cpp`, `online/client/network/http_session.cpp`; env `NHL_MATCH_SERVER`, `NHL_ACCOUNT_TOKEN` |
| Game <-> Blaze redirector | TCP `42124` (`Program.RedirectorPort`); SSL only if the certificate named by `CertPath` loads, otherwise plain (`Program.StartRedirectorServer`; `tools/deploy/README.md`: "there is usually none") | the game's own EA Blaze client | `online/client/network/xnet.cpp` makes every `*.ea.com` lookup resolve to `NHL_ONLINE_SERVER`; `online/blazeserver/Program.cs` `StartRedirectorServer` |
| Game <-> Blaze core | TCP `16767` (slot a) / `16768` (slot b) (`CoreServerPort`) | game | `online/blazeserver/ZamboniCoreServer.cs`, `Components/` |
| Game <-> match-server tunnel | UDP `47801`; packets start with `NHLT`; virtual addresses `10.66/16` | game (peer traffic, ping, voice) | `online/client/network/online.cpp` `JoinTunnel`, `online/client/network/datagrams.cpp` `TunnelReceive`; server side `online/matchserver/matchserver.py` `Tunnel`, `tunnelsplit.py` |
| Game <-> relay (Team Play/EASHL, optionally Versus) | UDP from `17600` up; relay ticks at 30 Hz | game and `ZamboniDedicated` | `online/zamboni/ZamboniDedicated/Dedicated.cs`; client side is the game's own multi-comm netcode |
| Blaze <-> match server | HTTP, header `X-Server-Key` | results, forfeits, club games, presence (with slot name), telemetry, `/api/server/verify`, `/api/server/name` | `online/blazeserver/MatchServerClient.cs`, `ResultForwarder.cs`, `ResultQueue.cs`, `Presence.cs`, `TelemetryForwarder.cs` |
| Blaze <-> game-server provider | ZProtocol v3 (one JSON line per TCP connection) to `3737`; PlayerLeaving back to `3939`; or NodeLink (nodes dial Blaze on `3940`) | reserve, destroy, join, leave | `online/blazeserver/GameServerCommunicator.cs`, `NodeLink.cs`, `online/zamboni/ZamboniGameServerProvider`, `online/rust/crates/node` |
| Blaze observer API <-> match server | HTTP, observer key | watchable-game list, website Watch | `online/blazeserver/Observers.cs`, `online/matchserver/spectate.py` |
| Redirector -> active Blaze slot | TCP `42124` answers with the core address read from `RedirectTargetFile` on every sign-in | blue/green slots | `online/blazeserver/Slots.cs`, `ZamboniConfig.RedirectTargetFile`; see [servers/blaze.md](servers/blaze.md) |

Production layout (from `tools/deploy/README.md`): `nhl-redirector` (TCP 42124), `nhl-blaze@a` and
`nhl-blaze@b` (TCP 16767/16768, UDP 17600-17999), `nhl-match` (TCP 8470), `nhl-tunnel` (UDP 47801),
`nhl-bot` (Discord bot) under `/opt/nhl`, with Caddy in front of the HTTP side. The staging stack
(`tools/deploy/staging/`) runs the same pieces under Docker Compose on a VPS behind its own Caddy at
`rinksidestaging.customrl.dev`. Deploy and operations detail is in
[workflows/deploy-and-operations.md](workflows/deploy-and-operations.md).

## Top-level folders

| Folder or file | What it is |
|---|---|
| [`offline/`](../offline/) | Franchise, roster upgrades, PWHL and mod loading |
| [`online/`](../online/) | Multiplayer client hooks and UI in `client/`, plus servers and relays |
| [`shared/`](../shared/) | Startup, filesystem, gameplay, input, media, rendering and diagnostics |
| [`launcher/`](../launcher/) | Desktop app, setup, installer and their shared Rust library |
| `shared/renderer/` | `shared/renderer/core/`: the Vulkan backend subclass, the ImGui overlay (F1 menu, chat box, rating card, lobby pictures), settings store. `shared/renderer/shaders/`: `nhl_grade.comp` (colour-grade compute shader) and its embedded header `nhl_grade_cs.h`. See [renderer.md](renderer.md). |
| `shared/gpu/` | Superseded "high-cut" experiments, still compiled in part: `shared/gpu/hooks/` (D3D9 resource-graph hooks, animation capture, plume present, SPIR-V probe, HLSL for a test triangle), `shared/gpu/spirv/` (a port of Xenia's Xenos-to-SPIR-V translator), `shared/gpu/smoke/` (standalone plume smoke test). Reference-only; new work targets `shared/renderer/`. See [game/probes-and-diagnostics.md](game/probes-and-diagnostics.md). |
| `tools/sdk/` | 34 patch files against the pinned ReXGlue SDK (`rexglue-*.patch`). Applied by `tools/build/setup_sdk.ps1`. See [build-and-sdk.md](build-and-sdk.md). |
| `generated/` | Output of `rexglue codegen` (about 181-185 recompiled `.cpp` files plus `nhllegacy_init.h`, a registration file and `rexglue.cmake`). Git-ignored (`/generated/`), roughly 374 MB; regenerate, never edit. `CMakeLists.txt` does `include(generated/rexglue.cmake)`. |
| `tools/` | Deployment scripts, the content pipeline, generators, analysis and RE helpers, and test harnesses. Sub-areas below. |
| `tools/build/` and `tools/e2e/` | `tools/build/`: the build drivers (`_*.bat`, `_env.bat`), `setup_sdk.ps1`, `fetch_thirdparty.ps1`, `build_view.ps1`. `tools/e2e/`: the PowerShell rigs that launch game copies (`otp_match.ps1`, `bench_playnow.ps1`, `online_test.ps1`, `rig/` ...) and the launcher tests. `tools/archive/`: retired build drivers and one-off renderer probes, kept for reference. |
| `tools/release/` | Cutting a release: `release.ps1` (build, package, publish), `stage.ps1` (to staging), `package_online.ps1`, `package_linux.ps1`, `fetch_ffmpeg.ps1`, `linux_tar.py`, `README.*.txt`, `THIRD-PARTY-NOTICES.txt`. `release/vendor/` (ffmpeg) is git-ignored. |
| `shared/assets/` | Files embedded into the exe as Windows resources: `branding/` (logo, wordmark, rank icons, Archivo fonts, `secondary.bc3`, `branding.rc.in`), `modern-teams/` (Seattle, Utah, Vegas logos as SVG/PNG, `logos.rc.in`). |
| `shared/assets/windows/` | Icon resources: `rinkside.ico`/`.png`/`.rc` (window and exe icon, `MAINICON`). |
| `documentation/` | This documentation. Older design notes and logs are in `documentation/archive/` (see [existing-docs-map.md](existing-docs-map.md)); the NHL 12 decompilation reference is in `documentation/reference/`. |
| `.github/workflows/` | `ci.yml` (match server, tools tests, Blaze build; branches master and staging), `ci-linux.yml` (the Rust servers and tools on Linux), `deploy-staging.yml` (push to `staging` deploys servers), `release.yml` (tag `v*` builds and publishes on a self-hosted Windows runner). |
| `third_party/` | Not tracked (`.gitignore`). `third_party/rexglue-sdk` (pinned SDK source + build + install), `third_party/plume` (high-cut RHI, pinned by `tools/build/fetch_thirdparty.ps1`). |
| `assets/` | Not tracked: `assets/default.xex`, the vanilla XEX used as the hash source for packaging. Copyrighted. |
| `out/` | Not tracked: build trees (`out/build/<name>`), SDK installs, release output (`out/release`), test-rig run folders. |
| `pgo/` | Not tracked: PGO profile data. |
| Root files | `CMakeLists.txt`, `CMakePresets.json`, `nhllegacy_manifest.toml`, `nhllegacy_functions.toml`, `README.md`, `AGENTS.md`, `CLAUDE.md` (imports `AGENTS.md`). `AGENTS.md`: "Never write unit tests after you write code", prefer end-to-end tests. Setup from a clean machine is `documentation/bootstrap.md`. |

### Services and tools

| Path | What it is | Doc |
|---|---|---|
| `online/blazeserver/` | C# Blaze server (adapted from Zamboni3); redirector, core server, game manager, results, slots, observers | [servers/blaze.md](servers/blaze.md) |
| `online/zamboni/` | Vendored Zamboni game servers: `ZamboniDedicated` (30 Hz relay), `ZamboniGameServerProvider`, `ZamboniUltimateTeam` (HUT), `ZamboniSynth` (synthetic match load tool) | [servers/zamboni.md](servers/zamboni.md) |
| `online/matchserver/` | Python standard-library server: accounts, stats, tunnel, website (`web/`), Discord bot, spectate, GM Connected, telemetry | [servers/matchserver.md](servers/matchserver.md), [online/gm-connected.md](online/gm-connected.md) |
| `online/rust/` | Multiplayer services, relay host, data tools and harnesses | [Workspace](../online/rust/) |
| `tools/replay/` | `nhl-trace-replay` and the in-host replay (`xtr_player.cpp`, `image_dump.cpp`), used by `NHL_REPLAY_XTR` | [renderer.md](renderer.md) |
| `tools/deploy/` | Server package build, `setup.sh`, blue/green deploy, staging compose, update publishing, roster publishing, tests with stub binaries | [workflows/deploy-and-operations.md](workflows/deploy-and-operations.md) |
| `tools/content/` | The content pipeline: rosters (`roster_*.py`), roster and picture packs, Xbox art (`art_x360.py`, `xpr2.py`, `rx2.py`), music, GM Connected templates (`gmc_template*.py`), branding art, `ui_patch.py`; their data files in `tools/content/data/`; their Python tests beside them | [tools/python-tools.md](tools/python-tools.md) |
| `tools/codegen/` | Generators whose output is committed alongside the client features: `gen_import_trace.py`, `gmc32_gen.py` + `gmc32_sites.py`, `guard_patch_gen.py` + `guard_patch_sites.py` | [build-and-sdk.md](build-and-sdk.md) |
| `tools/analysis/` | Readers of rig and bench output: `rig_report.py`, `suite_report.py`, `bench_pair.py`, `digest_compare.py`, `desync_compare.py`, `menu_bench.py`, ... | [workflows/testing-and-rigs.md](workflows/testing-and-rigs.md) |
| `tools/re/` | Reverse-engineering and debugging helpers: `func_at.py`, `find_callers.py`, `find_global_refs.py`, `annotate_guest_stacks.py`, `parse_minidump.py`, `apt_disasm.py`, `frontend_asset_probe.py`, ... | [tools/python-tools.md](tools/python-tools.md) |
| `tools/tests/` | Test harnesses: C# (`test_*.cs` + `.ps1` driver, compiled against `online/blazeserver` / `online/zamboni` sources), C++ (`test_*.cpp`), `test_slot_matchserver.py` (a fake match server) | [workflows/testing-and-rigs.md](workflows/testing-and-rigs.md) |
| `tools/archive/` | One-off renderer, trace and D3D9-era probes, kept for reference; not maintained | |
| `tools/tunables/` | Engine tunable schema builders (`build_schema.py`, `emit_runtime.py`, ...) and their data in `tools/tunables/data/` (`tunables_schema.tsv` ships beside the game) | [tools/python-tools.md](tools/python-tools.md) |
| `tools/vp6-converter/`, `tools/stick_widen/` | Small Rust tools (VP6 conversion, a stick-widen experiment) | [tools/python-tools.md](tools/python-tools.md) |
| `tools/re/missing_targets.toml`, `tools/re/materialized_targets.toml` | Raw outputs of the function-finder scripts (see [build-and-sdk.md](build-and-sdk.md)) | |

## Client source map

All files are compiled into `nhllegacy.exe` (see `CMakeLists.txt`). Hooks replace guest functions
or guest kernel imports; "probe" files are diagnostic and off unless their env var is set. Details
per file are in [re/function-index.md](re/function-index.md), [game/](game/) and [online/](online/).

| Area | Files | One line |
|---|---|---|
| App | `main.cpp`, `nhllegacy_app.h`, `pch_fixup.h` (force-included after the PCH, see [build-and-sdk.md](build-and-sdk.md)), `present_grade_compat.cpp` (defines the `present_grade_*` cvars), `menu_speed_assets.inc`, `branding.h`, `branding_assets.cpp`, `modern_teams.h`, `modern_team_assets.cpp`, `favorite_schedule.*`, `favorite_team_probe.cpp`, `language.*`, `profile.cpp`, `kernel_stubs.cpp` | Window title "RinkSide", generated menu assets, modern team logos, favourite-team tile, language memory, player 1 profile from `NHL_PROFILE_NAME`, XUsbcam stubs |
| File system | `union_device.*`, `loose_tree_device.*`, `injection_registry.*`, `rx2_ffi.h`, `shader_seed.*` | `cache:` union of a writable scratch dir over the read-only `_compiled` loose tree; `.dds` to `.rx2` synthesis; shader seed merge |
| Input and dev drivers | `input_block.cpp`, `pad_tuning.*`, `dev_pad.*`, `dev_watch.*`, `fast_boot.*`, `dev_bench_seed.cpp`, `menu_probe.*` | Pad override and overlay input gate; scripted pad `NHL_DEV_PAD`; write watchpoints; fast boot clock; bench seed |
| Performance | `cpu_affinity.cpp`, `cpu_sampler.cpp`, `frame_pacing.*`, `freelist_lock.cpp`, `thread_probe.cpp` | P-core pinning, 1 ms timer, sampler, frame cap through guest vblank rate, lock-free allocator atomics |
| Stability | `crash_report.*`, `heap_guard.cpp`, `script_stack_guard.cpp`, `diag_hooks.cpp` | `logs/crash_*.txt`, guard on engine `free` (`sub_82714390`), guard on the front-end script stack, diagnostics |
| Determinism (netcode) | `det_clock.cpp`, `det_log2.*`, `sim_sync_jobs.cpp`, `sim_camera_gate.cpp`, `sim_rng.cpp`, `sim_pass.h`, `camera_director_lock.cpp` | Make all copies of a match compute the same state; see [game/simulation-and-netplay.md](game/simulation-and-netplay.md) |
| Lockstep netplay | `netplay.*`, `netplay_hooks.cpp` | Two PCs exchange pad input per frame over UDP |
| Gameplay rule patches | `overtime.cpp`, `goalie_interference.cpp`, `shootout_camera.cpp`, `pro_unlocks.cpp`, `composite_readback.cpp`, `online/match_rules.cpp`, `online/fight_rules.cpp`, `online/three_on_three.cpp`, `online/lobby_positions.cpp`, `online/session_settings.cpp`, `online/hut_store.cpp`, `online/hut_goalie.cpp` | NHL 3-on-3 overtime, EASHL rule changes, 3v3 mode, HUT tweaks |
| Online core | `online/online.*`, `http_session.*` (the shared WinHTTP session), `online/tunnel_reuse.cpp`, `online/version_refusal.cpp`, `online/sync_vote.cpp`, `online/versus_repeat.cpp`, `account.*`, `chat*`, `name_tag*`, `name_tags.*`, `lobby_pictures.*`, `live_score.*`, `voice*` (incl. `voice_device.h`) | Xbox Live emulation, tunnel, account/friends/chat/voice, tags and pictures |
| Spectating | `online/observer*.cpp/.h`, `online/c1*.{h,cpp}`, `online/rink_feed.cpp`, `online/spectate_remote.cpp`, `online/observer_modes.h`, `online/trajectory_body.h` (layout of a world object's trajectory body), `spectate_ui.*`, `spectate_ui_assets.*` | Observer role, live join, website rink feed and Watch button |
| Probes | `online/probe*.cpp`, `online/desync_trace.cpp`, `score_probe.cpp`, `camera_probe.cpp`, `audio_probe.cpp`, `anim_decode.*`, `overall_weights_dump.h`, `tunable_*`, `stick_*`, `online/gmc_trace.cpp`, `online/import_trace.*` | Measurement and research tools, mostly env-gated; see [game/probes-and-diagnostics.md](game/probes-and-diagnostics.md) |
| GM Connected | `online/gmc32.*`, `online/gmc32_patched.gen.cpp`, `online/gmc_fixes.cpp`, `online/gmc_trace.cpp` | 32-team league code; see [online/gm-connected.md](online/gm-connected.md) |
| Video | `vp6_bridge.*` | Host ffmpeg decodes `.vp6` movies (`NHL_VP6_BRIDGE=1`, on in releases) because the recompiled decoder garbles frames |

`*.gen.cpp` files (`online/client/gm-connected/gmc32_patched.gen.cpp`, `shared/diagnostics/import_trace.gen.cpp`) are
generated by `tools/codegen/gmc32_gen.py` and `tools/codegen/gen_import_trace.py`; do not edit by hand.

## How a guest function is replaced (30-second version)

The generated code defines every game function `sub_XXXXXXXX` as a weak symbol plus an
`__imp__sub_XXXXXXXX` alias holding the original body. A hand-written
`extern "C" REX_FUNC(sub_XXXXXXXX) { ... }` (or `REX_HOOK_RAW(sub_XXXXXXXX)`, e.g. `online/client/netplay/det_clock.cpp`) in `offline/`, `online/client/` and `shared/` becomes the strong definition and replaces it
everywhere (direct calls and indirect calls through the function table). Inside, guest registers
are `ctx.r3.u32`, `ctx.lr`, guest memory is read with `REX_LOAD_U32(addr)` / `REX_STORE_U32`, and
`__imp__sub_XXXXXXXX(ctx, base)` calls the original (see `shared/runtime/heap_guard.cpp` for a complete small
example). Guest kernel imports are overridden the same way with `REX_EXTERN(__imp__Name)`
(`shared/runtime/kernel_stubs.cpp`) or `REX_HOOK(__imp__Name, Fn)` (`shared/input/input_block.cpp`). Data is big-endian; `REX_LOAD_*` byte-swaps. Full guide:
[re/hooking-guide.md](re/hooking-guide.md).

## Online flow, from launch to a played match

Numbered in time order. Items marked (inferred) are read from names and comments rather than from
a single place that states them.

1. **Sign in (launcher).** The launcher (`launcher/app`) holds a session token
   in `launcher.json` (see below). The account is on the match server (`/api/register`,
   `/api/login`, or Discord via `/api/discord/*`).
2. **Pre-launch sync.** `start_game` (`launcher/app/src/app.rs`) updates the roster pack
   (`packs::sync_roster_pack`, `/rosters/latest.nhlpack`) and, unless turned off, the photo/logo
   packs. Online it then calls `POST /api/game-ticket` with the release version and platform. HTTP
   401 means sign in again; 426 means a newer release is out (the launcher updates itself and does
   not start the game).
3. **Game start.** `launcher/core/src/launch.rs` `start_game` runs `nhllegacy.exe` (through
   Proton/wine on Linux) in the install folder with `--user_data_root <config>/saves/<id_name>` and
   this environment: `NHL_PROFILE_NAME`, `NHL_PROFILE_ID`, `NHL_MATCH_SERVER`, `NHL_ACCOUNT_TOKEN`,
   `DISABLE_CH_LAYER=1`, and for online `NHL_ONLINE=1`, `NHL_ONLINE_SERVER=<host>`,
   `NHL_ONLINE_TUNNEL=<host>:47801`, `NHL_RINKSIDE_VERSION`, `NHL_RINKSIDE_PLATFORM`,
   `NHL_ONLINE_TICKET=<ticket>`.
4. **Host boot.** `NhllegacyApp::OnPreSetup` sets cvars and picks the graphics system (Vulkan by
   default, `NHL_VK_BACKEND=1` is set for you); `OnPostSetup` mounts the `cache:` union device and keeps the PC and display awake for the session
   (`SetThreadExecutionState`: a controller never resets Windows' idle timer; `tools/e2e/stay_awake_check.ps1`);
   `LaunchModule` starts the guest. Boot wait is mostly the game's own clock (`shared/app/fast_boot.cpp`).
5. **Xbox Live emulation.** With `NHL_ONLINE=1`, the [client network layer](../online/client/README.md) overrides the guest's
   Xbox Live and network imports. Player 1 is signed in under an online XUID derived from the
   profile name (`ProfileIdName()`; `NHL_PROFILE_ID` first, so the XUID survives a rename).
6. **Tunnel.** `JoinTunnel` sends UDP `HELLO` packets (`NHLT`, nonce, XUID, ticket) to
   `NHL_ONLINE_TUNNEL` up to 8 times; the reply carries a virtual address in `10.66/16` that the
   console advertises in its XNADDR. Datagrams the game sends to such addresses are forwarded by
   the tunnel to the other player, so nobody forwards a port. A background thread re-sends HELLO
   every couple of seconds (keeps the entry and measures ping, `ServerPingMs()`).
7. **Blaze sign-in.** Every `*.ea.com` lookup resolves to `NHL_ONLINE_SERVER`. The game contacts
   the redirector (TCP 42124), which answers with the core server of the active slot; the game then
   logs in with `xboxLogin` (no PSN). With `RequireVerifiedPlayers` the Blaze server checks the
   ticket with the match server (`GET /api/server/verify?xuid=&ip=`).
8. **Matchmaking and game creation.** The game's own game-manager screens create or join a Blaze
   game. A refused join while a slot drains or the release is outdated shows a custom popup
   (`online/client/network/version_refusal.cpp`). Presence is reported to the match server.
9. **Topology.** `GameManager.TopologyFor` / `CreateGameAsync` (`online/blazeserver/Components/Blaze/GameManager.cs`)
   pick it per game: a search asking for `CLIENT_SERVER_DEDICATED` with more than 2 players gets a
   dedicated server; every other online game (any OSDK game mode: Versus, the Online Shootout, HUT,
   Play a Friend) gets one too while `VersusOnGameServer` is on (default on); with it off they use
   the config value `ZamboniTopology` (default `PeerHosted`). A matched head-to-head pair,
   both of them outside North America (`PeerOnlyOutsideNorthAmerica`, by their addresses), is first
   probed (`PeerWhenFaster`, default on): the match server's tunnel has the two games ping each
   other directly, and the game is peer hosted instead when either player is `PeerFarMs` or more from
   the server. A two-player lobby (`createGame`) stays on the server: who joins is not known yet. `ServerGame.CreateAsync` falls back to a peer host when no
   provider has an instance (no relay, provider down): the game's topology, host slot and host
   address are made over as peer hosted, so the creator hosts (Blaze logs `no game server instance`).
   - Peer hosted (two players outside North America far from the server, or with `VersusOnGameServer` off): the two
     games run the game's own symmetric lockstep, over the direct path while it answers and is
     faster, else through the match-server tunnel (`online/client/network/direct_path.h`).
   - Online Team Play and EASHL (the team modes; the game uses its multi comm for OSDK
     3/5/7/8/9/10 per `documentation/archive/netcode-research/facts.md`): a dedicated relay. Blaze reserves an instance
     through the provider (`GameServerCommunicator`): in-process (`StartLocalGameServerProvider`),
     over ZProtocol, or via `rinkside-node` (NodeLink). The relay is `ZamboniDedicated` (UDP, from
     port 17600), ticking at 30 Hz.
10. **The match.** Every copy simulates the whole game (deterministic lockstep, NetGameDist). The
    relay (or the peer) only merges and forwards controller input. Determinism patches in `online/client/netplay/`
    keep copies in step; the sync check, rewind and `SyncVote` live in the game and relay. See
    [game/simulation-and-netplay.md](game/simulation-and-netplay.md) and
    `documentation/archive/netcode-research/facts.md` (the verified facts of the netcode).
11. **Results.** When the match ends Blaze posts the game to the match server
    (`POST /api/server/results`, `/api/server/forfeit`, `/api/server/club-game`, with `X-Server-Key`
    and an idempotency key; posts queue in `ResultQueuePath` and retry). The match server moves
    ratings (ranked modes), and the game later fetches the player's last ranked change
    (`/api/players/<name>/last-ranked`) for the rating card. Telemetry (relay ticks, per-player
    quality) goes to `POST /api/server/telemetry`.
12. **Spectating (optional).** A spectator's game, or a headless observer copy started with
    `NHL_OBSERVER=1`, joins as a slotless `@` member and plays the relay's input stream; the website's
    Watch button works through `POST /api/spectate` and the game's long poll
    (`online/client/spectating/spectate_remote.cpp`). See [online/spectating.md](online/spectating.md).

Lockstep without any server (`NHL_NETPLAY=host | join:<ip>`, `online/client/netplay/netplay.cpp`) is a separate,
older two-PC path that bypasses Blaze and XNet entirely.

## Process and thread model of the game

One process: `nhllegacy.exe`. All guest code runs on host threads created from the guest's own
`ExCreateThread` calls (real Win32 threads on host stacks, which is why emulator-style save states
are impossible). `generated`, the SDK DLL (`rexruntime.dll`) and the hooks share the process.

**Guest threads.** `documentation/re/evidence/guest_stacks.txt` is a stack-sampler dump (snapshot at t=30 s,
28 guest threads, `tid=NNNN lr= r1=`, stacks as `<-`-chained return addresses; dumped by
`DumpGuestStacksOnce` in `shared/diagnostics/diag_hooks.cpp`, which is compiled out with `g_stacks_on = false`;
`tools/re/annotate_guest_stacks.py` maps addresses to `sub_` names using a generated
`nhllegacy_register.cpp`). Every stack ends in `83074164 <- 00000000`, so `0x83074164` is the guest
thread entry trampoline (inferred; `documentation/archive/vp6-fork-investigation.md` names the same chain). The
thread set known from running builds (`documentation/reference/nhl12-decomp-reference/architecture/threading.md`,
`documentation/archive/netcode-research/facts.md`):

| Guest thread | Role | Notes |
|---|---|---|
| NHL Sim Thread | Gameplay simulation, fixed 60 Hz step, separate from rendering | Online it advances 2 sim frames per merged network record and up to 10 sim frames per pass; the pass function is `sub_828ADFD8` (`online/client/netplay/sim_sync_jobs.cpp` tags the thread). Lockstep-sensitive. |
| NHL Render | Variable-rate drawing; gameplay is drawn from the replay module's 30 Hz render-state frames | UI/draw side, not simulation state |
| JobManager workers | `EA::Jobs` worker pool; `NHL_DET_SYNCJOBS=1` runs sim-pass jobs inline on the sim thread | Job manager object at `0x83BF91A0` |
| AssetStream | Background load, unpack, translate | |
| XMA audio worker | Feeds the XMA decoder | |
| Mixer and others | The mixer frame is `sub_830A93D8` (`shared/diagnostics/audio_probe.cpp`) | |

Gameplay speed follows the guest clock, not the frame rate (checked: 6.0 game-seconds per real
second at the stock cap and at a 120 fps cap; `shared/performance/frame_pacing.cpp`).

**SDK host threads** (names from the patches and docs): the UI/message-loop thread (window, ImGui,
SDL gamepad pump deferred there by `tools/sdk/rexglue-no-resize-mid-paint.patch` and
`rexglue-sdl-gamepads-on-ui-thread.patch`), the GPU command-processor thread (guest PM4 ring),
the guest vblank thread (high-resolution timer, `tools/sdk/rexglue-vblank-precise-timer.patch`), the
timer-queue thread (`rexglue-cp-cpu-round2.patch`, `rexglue-timer-queue-hires.patch`), the
Vulkan submission worker (`rexglue-vk-async-submit.patch`, `REX_VK_ASYNC_SUBMIT=0` disables), the
SDL audio driver and the XMA decoder.

**RinkSide host threads** (all `std::thread`, mostly detached, started lazily): HTTP workers
(`account.cpp`, `chat.cpp`, `name_tags.cpp`, `live_score.cpp`, `lobby_pictures.cpp`, rating card
poll), tunnel receive and ping (`datagrams.cpp`, `online.cpp`), voice service and WASAPI capture/render threads
(`voice.cpp`, `voice_wasapi.cpp`), observer feed/walk/camera input threads (`observer_*.cpp`),
rink feed and spectate poll, probe watchers, the VP6 ffmpeg reader (`vp6_bridge.cpp`), the
exclusive-fullscreen watcher (`WatchExclusiveFullscreen` in `nhllegacy_app.h`, polls every 150 ms)
and dev tools (CPU sampler, write watchpoints, scripted pad worker).

**Shutdown.** The normal teardown hangs when the guest is mid-lifecycle, so the overlay's
"Exit Game" (`on_exit`) flushes the log and calls `TerminateProcess`. The same applies to replay and
dump modes. In PGO-instrumented builds the profile is flushed first (`__llvm_profile_write_file`).

**Startup hardware tuning** (`OnPreSetup`): `rex_pin_pcores_if_hybrid()` pins the process to
Intel P-cores (`NHL_PIN_PCORES=0` disables; no-op on AMD), `rex_request_timer_resolution()` asks
for a 1 ms timer and no power throttling (`NHL_TIMER_RESOLUTION=0` skips).

**Graphics path.** `NHL_VK_BACKEND` is set to `1` automatically unless `NHL_VK_BACKEND_OFF` is set
(then the older D3D12 subclass `NhlD3D12GraphicsSystem` is used). Render-target path default is host
render targets (`fbo`); `NHL_VK_RT_PATH=fsi` selects EDRAM emulation through fragment shader
interlock. Resolve readback to guest RAM is on (`readback_resolve=some`, size gate
`NHL_VK_READBACK_MAX_LEN`, default 3,000,000 bytes) because the game composites equipment textures
on the CPU. See [renderer.md](renderer.md).

## Configuration and user data locations

| What | Where | Written by | Read by |
|---|---|---|---|
| Launcher settings and session token | `%APPDATA%\NHLLegacyOnline\launcher.json` (Linux: `$XDG_CONFIG_HOME/NHLLegacyOnline`); `RINKSIDE_CONFIG_DIR` replaces the folder | launcher | launcher; keys: `server`, `main_server` and `main_token` (the main server and session to return to while a dev is on staging), `token`, `username`, `id_name`, `install_dir`, `last_iso`, `offline`, `classic_rosters`, `auto_update`, `runner`, `proton_dir`, `theme` (`launcher/core/src/config.rs`) |
| Game saves (`--user_data_root`) | `<config dir>/saves/<id_name>` (or `local`) | game via SDK | game; also `language.txt`, `nhl-schedule/` (favourite team) under it |
| Game install | `<install_dir>`: `nhllegacy.exe`, `rexruntime.dll`, FFX DLL, `game/` (extracted data), `ffmpeg.exe`, `nhl-legacy-builder.exe`, `payload/` | builder / installer | |
| Game data root | `--game_data_root`; default `<exe folder>/game` when that dir exists (`OnConfigurePaths`) | | `game/default.xex`, `game/_compiled` (loose tree), `game/_mods`, `game/_loose_tex` |
| Overlay/enhancement settings | `nhl_enhancements.ini` beside the exe, `key=value` lines (`shared/renderer/core/nhl_settings.h`): `supersampling`, `shadow_filter_linear`, `shadow_softness`, `anisotropic`, `fxaa`, `window_width`, `window_height`, `fullscreen`, `display_mode`, `fullscreen_kind`, `monitor`, `vsync`, `fps_cap` (default -1 = uncapped), `show_fps`, `show_ping`, `hud_*`, `menu_*`, `chat_*`, `ffx_effect`, `ffx_cas_sharpness`, `ffx_fsr_sharpness`, `grade_*` | overlay and launcher (`launcher/core/src/game_settings.rs`) | `OnPreSetup` (restart-required keys) |
| Engine tunable overrides | `nhl_tunables.json` beside the exe (`shared/gameplay/tunable_runtime.h`) | overlay | tunable store |
| Chat filter extra words | `chat_filter.txt` beside the exe | | `online/client/social/chat_filter.cpp` |
| Crash reports | `logs/crash_<UTC time>.txt` beside the exe | `shared/diagnostics/crash_report.cpp` | launcher uploads to `/api/reports` |
| Guest scratch `cache:` | `<cache_root>/guest` (SDK `cache_root`, `--cache_root`) | game | game; `fe/` subfolder is deleted on every start |
| Generated menu assets | `<cache_root>/generated` | `branding::PrepareAssets` | `LooseTreeDevice::SetGeneratedRoot` |
| Shader storage seed | `shader_seed.*` files beside the exe, merged into the SDK shader storage in `OnPostSetup` | release packaging | `shared/media/shader_seed.cpp` |
| Server address in a release | `server.txt` in the release root | `package_online.ps1 -Server` | launcher/setup |
| Build caches | `%LOCALAPPDATA%\rinkside-build-cache` (`RINKSIDE_CACHE_DIR`) | build scripts | see [build-and-sdk.md](build-and-sdk.md) |
| Blaze server config | `zamboni-config.yml` per slot (`online/blazeserver/ZamboniConfig.cs`), `game-server-provider-config.yml` | operator | Blaze |
| Match server | `--db matchserver.db` (SQLite), `--rosters`, `--updates`, `--telemetry-dir`, `--admins-file`, `--server-key`, `--role api|tunnel|all` | operator | see [servers/matchserver.md](servers/matchserver.md) |

### Main environment variables (read in `shared/app/nhllegacy_app.h` unless another file is named; full lists are in the per-area docs)

| Variable | Effect |
|---|---|
| `NHL_VK_BACKEND`, `NHL_VK_BACKEND_OFF` | Vulkan backend on (default, set automatically) / force legacy D3D12 |
| `NHL_VK_RT_PATH` | `fbo` (default) or `fsi` |
| `NHL_VK_NO_VSYNC`, `NHL_VK_PRESENT_IMMEDIATE` | uncap present / prefer immediate over mailbox |
| `NHL_VK_NO_READBACK`, `NHL_VK_READBACK_MODE`, `NHL_VK_READBACK_MAX_LEN` | resolve readback control (read by SDK patch `rexglue-vulkan-nhl-legacy-bd9b519.patch`) |
| `NHL_CLEAR_PAGE_STATE` | frame-end page refresh back on |
| `NHL_AUDIO_MAXQFRAMES` | audio queue depth (default 16) |
| `NHL_VK_WINDOW=<w>x<h>`, `NHL_VK_FULLSCREEN=0|1|2`, `NHL_VK_MONITOR` | window overrides for rigs |
| `NHL_VK_SS`, `NHL_VK_SS_ALLOW_UNSAFE` | supersampling scale (1-2; cap lifted for debugging only) |
| `NHL_VK_SHADOW_FILTER`, `NHL_VK_SHADOW_BLUR` | shadow softening |
| `NHL_DEV_OVERLAYS=1` | keep the SDK developer overlays (F3, F4, backtick) |
| `NHL_LOG_LEVEL` | SDK log level |
| `NHL_PIN_PCORES`, `NHL_TIMER_RESOLUTION` | startup hardware tuning (`shared/performance/cpu_affinity.cpp`) |
| `NHL_FPS_CAP` | overrides `fps_cap` (`shared/performance/frame_pacing.cpp`) |
| `NHL_REPLAY_XTR`, `NHL_REPLAY_BENCH` | replay a captured frame through the live backend, write `replay_frame.png`, exit |
| `NHL_DUMP_IMAGE`, `NHL_DUMP_OVERALL_WEIGHTS`, `NHL_DUMP_OVERALL_RUNTIME`, `NHL_DUMP_TUNABLES`, `NHL_DUMP_TUNABLES_RUNTIME`, `NHL_DUMP_DELAY_MS`, `NHL_ANIM_DECODE` | one-shot RE dumps; write files beside the exe and exit |
| `NHL_PGO_INSTRUMENT` (compile define), `NHL_PGO_DUMP_AFTER` | PGO profile capture |
| `NHL_BACKEND=beta`, `NHL_BETA_*` | superseded owned-D3D12 takeover |
| `NHL_NETPLAY` | lockstep netplay (`host` or `join:<ip>`; `online/client/netplay/netplay.cpp`) |
| `NHL_ONLINE`, `NHL_ONLINE_SERVER`, `NHL_ONLINE_TUNNEL`, `NHL_ONLINE_TICKET`, `NHL_ONLINE_IP`, `NHL_ONLINE_TRACE` | online mode (`online/client/network/online.h`) |

## Branches, CI and where changes ship

- `master` is the shipping line; `staging` is the pre-production line (CI runs on pushes and pull requests to both, `.github/workflows/ci.yml`, `ci-linux.yml`; `deploy-staging.yml` deploys the staging servers on a push to `staging` only); feature work lands by pull request into `staging`, then master.
- A tag `v*` (or manual run) triggers `release.yml` on a self-hosted Windows runner running `tools/release/release.ps1`, which builds the optimized game (`tools/build/_build_vk_opt.bat`) and the Rust launcher, packages with `tools/release/package_online.ps1 -Rust`, publishes the update with `tools/deploy/publish_update.ps1`, then attaches `RinkSide-Setup.exe` and the zip to a GitHub release.
- `tools/release/stage.ps1` does the same for the staging server and dev accounts only.
- Game builds are manual on a developer PC (no hosted runner has the SDK and generated code). `tools/release/release.ps1` links `generated\` and `third_party\` from a development tree named in `NHL_DEV_TREE`.

## Gotchas

- `generated/` and `third_party/` are not in git. A fresh checkout cannot build until `tools/build/setup_sdk.ps1` and `rexglue codegen` have run ([build-and-sdk.md](build-and-sdk.md)).
- `nhllegacy_manifest.toml` committed in git holds a developer's local `game_root` / `file_path` (a Windows Downloads path); point both at your own `default.xex` before codegen. Do not commit that change.
- The shipped exe is the optimized non-PGO build (`win-amd64-vk-opt`); `tools/release/release.ps1` builds `_build_vk_opt.bat`.
- Release `server.txt` and `launcher.json` name the server; the default server is `DEFAULT_SERVER` in `launcher/core/src/config.rs`.
- The game is a Windows program even on Linux (Proton/wine); the Linux launcher is an AppImage (`online/rust/README.md`).
- Several archived docs (`documentation/archive/`) describe retired designs (high-cut plume path, owned D3D12 "beta" takeover, D3D12 as main backend). Trust [existing-docs-map.md](existing-docs-map.md) and `documentation/archive/current-status.md` for what is current.
- Hooks that run in the simulation are lockstep-sensitive: any change that makes one copy's sim state differ from another's desyncs online matches. Hooks that only touch UI or rendering are safe in that sense. Each hook doc says which is which.
