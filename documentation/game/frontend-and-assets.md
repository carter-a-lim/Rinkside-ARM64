# Front end, assets, accounts, chat and voice

The [branding asset builder](../../shared/frontend/branding_assets.cpp) includes feature-specific patches.
Lobby forms and session grids live in [lobby_menu_assets.inc](../../online/client/lobby/lobby_menu_assets.inc).
Player cards and names live in [player_card_assets.inc](../../online/client/profile/player_card_assets.inc) and [ranked_names.inc](../../online/client/profile/ranked_names.inc).
The [texture codec](../../shared/frontend/texture_codec.inc), [title art](../../shared/frontend/title_assets.inc), [arena art](../../shared/frontend/arena_branding.inc), [menu images](../../shared/frontend/menu_images.inc) and [controller art](../../shared/input/ps_button_art.inc) share the builder's private helpers.

Summary
- Area: the host-side code in `offline/`, `online/client/` and `shared/` that touches menus, UI text, assets served to the guest, the signed-in account, text chat, voice chat, and app start-up/settings wiring.
- Lives in: `shared/app/nhllegacy_app.h` (the app class; everything is wired from here), plus the files listed below. Guest hooks are `extern "C" REX_FUNC(sub_XXXXXXXX)` / `REX_HOOK_RAW(sub_XXXXXXXX)`; `__imp__sub_XXXXXXXX` is the original recompiled function.
- Fit: the game (EA NHL Legacy, recompiled to x86-64 through the ReXGlue SDK) draws its menus with the ION / Apt (Flash-like) front end loading `fe/...*.big` archives. RinkSide changes what it shows by (a) serving patched or generated files through a loose-file device, (b) hooking a few guest functions, (c) drawing an ImGui overlay (`shared/renderer/core/nhl_*.cpp`, not documented here) on top.
- Almost everything here is UI/host only. The lockstep-sensitive code is in `online/client/netplay/netplay*.cpp`, `online/client/netplay/sim_*.cpp` ([simulation-and-netplay.md](simulation-and-netplay.md)); the exceptions in this area are the pad path in `shared/input/input_block.cpp` (section 13), the `UpdateMatchRules` call from the chat pump hook (section 11) and, indirectly, the pro attribute/boost unlocks (section 19).
- Related: [probes-and-diagnostics.md](probes-and-diagnostics.md), [../online/client-online.md](../online/client-online.md), [../online/spectating.md](../online/spectating.md), [../re/hooking-guide.md](../re/hooking-guide.md), [../re/ui-scripts-and-assets.md](../re/ui-scripts-and-assets.md), [../re/function-index.md](../re/function-index.md), [../architecture.md](../architecture.md), [../build-and-sdk.md](../build-and-sdk.md), [../renderer.md](../renderer.md).

Conventions: "guest" = the recompiled game; "host" = our x86-64 code; `sub_8xxxxxxx` = guest function by its Xbox 360 address. "UI only" = does not run in or change the match simulation. Env vars are `NHL_*`; most are set by the launcher or by test rigs ([../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md)).

## Native menu colors and focus art

The native theme uses white, transparent artwork for the emblem, lettering, stacked
Press Start logo and horizontal ticker logo (resources 10238 through 10241).
To refresh the exports, make `@resvg/resvg-js@2.6.2` available to Node and run
`node tools/content/export_menu_logos.cjs`. Commit both the white SVGs and the PNG
textures exported from the red vector originals. The client embeds the PNGs and
needs no SVG runtime. `DrawSlotLogo` uses the alpha of these exports to render
black logos on the boot splash and Play Now loading panels. The boot splash uses
center-ice markings scaled to screen height. Direct startup keeps the ice behind the title.
The optional interactive Press Start screen uses the main menu arena
in entry 2 of `03_pressstart.big`, shaded behind the native prompt. Its logo,
the sidebar logo and the footer stay white.

[native_menu_theme.inc](../../shared/frontend/native_menu_theme.inc) updates ION archives in
the generated cache during branding. It uses the website and launcher palette for the main menu,
arena backdrops and ticker. The game still draws its own menus. The theme does not enable or
require the full-screen overlay, change navigation or adjust the game's render resolution.

The main menu uses [RinkSide Arena](../../shared/assets/branding/rinkside-arena.png), an original
static rink scene. [BuildArena](../../shared/frontend/native_menu_arena.inc) replaces the decorative
glow in `fe/ion/game/background/nhlmainmenubackground.big` with a continuous 1792×1008 image.
Entry 57 holds the texture, 58 the two triangles and 0 the display list and shape bounds.
The live TV sits at depth 147 above the rink at depth 146. The old scenery
remains available to the movie's scripts with its drawing alpha zeroed. The game fonts stay
unchanged. To check a replacement, inspect the stage edges, logo, matchup and footer at
Play and in its submenu, then enter team selection and return to the main menu.

[BuildMatchup](../../shared/frontend/native_menu_matchup.inc) changes the native
`game/components/nhlbackgroundmovieplayer.big` under `fe/ion`. Entries 5 and 6 form the
thin frame shared with video playback. Entries 9 and 10 draw the graphite background only
behind a scheduled matchup. The script still sets each crest, localized separator and
date. The reflected date has zero opacity. The original video placeholder stays intact.

[Native navigation](../../shared/frontend/native_menu_navigation.inc) styles the menu rows,
section headings, ticker and message center. The sidebar uses one continuous charcoal
gradient in texture 107, fading into the arena near the logo and darkening behind the
lower labels. Shape 108 maps the gradient across the original rail. The other two
overlapping strips are transparent so their boundaries stay invisible.

[Native panel artwork](../../shared/frontend/native_menu_panels.inc) replaces the glass
and metallic highlights in `nhlmainframe`, `nhlmainframetitle` and `stdcontrols`.
The room browser and Team Play share these controls with other native menus.
The focus row uses separate end caps so the red rail stays the same width as the row stretches.
The [lobby guide](../online/community-lobby.md#native-lobbies-and-lobby-setup) uses Apt fields
and the same controller detection as the footer.

The notification style is applied after
`WithWelcomeMessage` on each launch, including cache hits. The original scroll field,
page and link controls stay in the movie.

For a release-equivalent preview, set `--game_data_root` to the launcher's installed
`game` folder and use a separate user and cache root. Check for
`_mods/fe/ion/game/menus/mainmenuitems.big` there. The [menu pack builder](../../tools/content/ui_patch.py)
provides Leaderboards, Lobby and the custom Featured list. The runtime's direct Lobby
shortcut alone does not install those rows into a stock game.

In `game/components/menu.big` under `fe/ion`, entries 33 and 37 hold the selection bar and arrow.
The 512×64 bar has rounded corners and a red end behind the 64×64 white chevron. The arrow stays
in its own movie so the original menu can control its visibility. The fill transforms in shapes 34 and 38 scale with them,
leaving the original vertices, text and input targets in place. The theme runs after logo replacement
so the generated title in entry 118 survives. The native theme also redraws the footer wordmark and controller face buttons at 4×
resolution on both axes. PlayStation Options, Create and Guide use the same scale.
`RedrawQuad` verifies the original texture and fill transform, scales the fill including
its origin and stores lossless pixels. Screen positions and input targets stay fixed.
Xbox ABXY caps are rendered procedurally. The icon cache keys include the controller family.

On Vulkan, the theme suspends standard FXAA during menu frames to preserve fine text.
The renderer restores it when match loading or gameplay begins. The extreme preset
and the saved graphics settings stay unchanged.

Set `NHL_NATIVE_MENU_THEME=0` before starting the client to compare the original colors.
The setting participates in the cache stamp. Close all clients before switching. A player mod that
provides a target archive takes priority over the theme. An incompatible archive keeps its previous
artwork and logs a `[native-menu]` warning.

The native sidebar displays the white stacked logo above Play. For both the bright and dim
movies under `fe/ion/artassets/playermenubackgrounds/`, `WithMenuLogo` doubles the texture
resolution and adjusts its fill without resizing the movie. Identical archives share a hard link
per state when supported.
The startup artwork, ticker and in-game trophy are independent. The standalone
[red RinkSide emblem](../../shared/assets/branding/rinkside-red.svg) uses the launcher's
proportions on a transparent square canvas and is not drawn in the sidebar.

## Where is ...

| Concept / task | File and symbol |
|---|---|
| App start-up, SDK cvars, env switches, loose-file mount, overlay creation | `shared/app/nhllegacy_app.h`: `NhllegacyApp::OnPreSetup`, `OnConfigurePaths`, `OnPreLaunchModule`, `OnPostSetup`, `OnConfigureFonts`, `OnCreateDialogs`, `LaunchModule`, `OnShutdown` |
| Which renderer is chosen (Vulkan vs D3D12) | `OnPreSetup` (`NHL_VK_BACKEND`, `NHL_VK_BACKEND_OFF`) |
| Offline dump / scan modes (`NHL_DUMP_*`, `NHL_ANIM_DECODE`, `NHL_REPLAY_XTR`) | `NhllegacyApp::LaunchModule` |
| Window size, fullscreen, vsync, FPS cap, FSR/CAS, color grade, shadows | `OnPreSetup` (reads `nhl::Load*` from `shared/renderer/core/nhl_settings.h`) |
| Game-data file overlay (`_compiled`, `_mods`, generated, `_loose_tex`) | `shared/filesystem/union_device.*`, `shared/filesystem/loose_tree_device.*`, mounted in `OnPostSetup` |
| RinkSide logos replacing EA logos in menus/arenas | `shared/frontend/branding_assets.cpp`: `kSlots`, `RedrawMenuLogos`, `PatchArenaTextures`, `kArenaSlots` |
| Ranked name/Elo/rank color on team select, leaderboard card, welcome message | `shared/frontend/branding_assets.cpp`: `WithRankedPlayerNames`, `WithRankCard`, `WithWelcomeMessage`, `WriteRankIcons` |
| Online player card (Team Play lobby header): Team Play W-L-OTL, PTS, GP | `online/client/profile/otp_card.cpp` (values), `shared/frontend/branding_assets.cpp` `WithOtpPlayerCard` (labels) |
| Hiding the EA intro movie / autosave notice | `shared/frontend/branding_assets.cpp`: `WithInvisibleBootMovie`, `WithoutAutosaveNotice` |
| PlayStation button icons with a PlayStation controller | `shared/input/ps_buttons.cpp` (detection, `Serve`; the PlayStation-pad answer is cached for 1 s), `shared/frontend/branding_assets.cpp` `PlayStationButton`, art `tools/content/ps_button_art.py` -> `shared/assets/branding/ps/` |
| Faster menu transitions | `shared/frontend/menu_speed_assets.inc`: `PrepareMenuSpeedAssets` |
| Spectator front-end movies (generated) | `online/client/spectating/spectate_ui_assets.inc`, `online/client/spectating/spectate_ui_assets.h` (flow: [../online/spectating.md](../online/spectating.md)) |
| Seattle / Vegas / Utah as frontend teams | `shared/frontend/modern_teams.h`, `shared/frontend/modern_team_assets.cpp`, `shared/frontend/favorite_team_probe.cpp` |
| Favourite-team TV tile (next game date) | `shared/frontend/favorite_schedule.*`, `shared/frontend/favorite_team_probe.cpp` |
| Language picker memory | `shared/app/language.cpp` (hooks `sub_826F2EC8`, `sub_826F53D0`) |
| Account (token, friends, profile, online list) | `online/client/profile/account.h` / `online/client/profile/account.cpp` |
| Discord Rich Presence (mode, score, clock on the Discord profile) | `online/client/social/discord_presence.h` / `.cpp`, section 7.1 |
| Player name / XUID given to the game | `shared/profile/profile.cpp` (hooks `XamUserGetName`, `XamUserGetSigninInfo`, `XamUserGetXUID`) |
| Saves that survive the PC going down (backups, put back at boot) | `shared/profile/save_guard.h/.cpp`, section 6.0; rig `tools/e2e/save_guard_test.ps1` |
| Roster saves from before the 32-team roster ("damaged"), upgraded at boot | `offline/rosters/roster_upgrade.h/.cpp`, `offline/rosters/save_migration.cpp` `UpgradeOldRosterSaves`, section 6.1 |
| Rank/role color of gamertags on the ice | `online/client/profile/name_tag_hooks.cpp`, `online/client/profile/name_tags.*` |
| Player pictures beside names in menus | `online/client/lobby/lobby_pictures.*` |
| Live score of an online game sent to the server | `online/client/match/live_score.*` |
| Text chat (game room + global room) | `online/client/social/chat.*`, `online/client/social/chat_hooks.cpp`, `online/client/social/chat_filter.*` |
| Voice chat | `online/client/social/voice.*`, `online/client/social/voice_device.h`, `online/client/social/voice_wasapi.cpp` |
| Controller input hook (overlay block, invite stick, focus, netplay/dev pad priority) | `shared/input/input_block.cpp` (`NhlXamInputGetState`) |
| Keyboard and mouse in the menus (arrows/WASD = d-pad, Space = A, left click selects the pointed control, Esc/Backspace/right click = B, wheel = up/down, X, Y, Q/E = bumpers, 1/3 or Page Up/Down = triggers, Tab = Start; [match keys](../../README.md#keyboard-controls) use both sticks; with no controller the keyboard is controller 1, reported connected by the capabilities hook in `online/client/netplay/netplay_hooks.cpp`; Enter confirms in interactive full-screen menus and opens chat during gameplay, T opens menu chat; launcher setting `menu_kbm`, on by default). PRESS START takes any button, trigger or key (not modifiers/F-keys), always: from `03_pressstart.big` opening to the next `fe\` file (`menu_kbm::OnAssetOpen` from `shared/filesystem/loose_tree_device.cpp`); buttons held as the title leaves stay hidden from the next screen until released. The full-screen menu also queues early presses during initialization and holds them until the title accepts Start. The generated welcome movie calls its own Continue delegate on transition completion. `WithDirectLobby` routes the main menu's OPTION_TOP directly to `gLoginMenuAction` with `gLoadRoomListCb` and the default filter. Pointer clicks on other tiles resolve the visible ordinal against the current menu holder, excluding headers and hidden items. The manager sets that index and activates the selected item directly. `WithPointerRows` selects the clicked row in session settings and standard confirmations before the native handler runs. The notification clears its hidden button binding so it cannot intercept Y. A key counts only while Windows (`GetAsyncKeyState`) also says it is down: the SDK window drops `WM_SYSKEYUP`, so a key let go under Alt (or out of focus) would stay down in ImGui and hold its button on controller 1 for good, killing the real pad's press of it | `shared/input/menu_kbm.*`, fed by `NhlEnhancementsDialog::FeedKeys` (`shared/renderer/core/nhl_overlay.cpp`) |
| Crash report files (`logs/crash_*.txt`) | `shared/diagnostics/crash_report.*` |
| Helmet/glove composite texture bug fix | `shared/media/composite_readback.cpp` |
| Pipeline/shader cache seeding | `shared/media/shader_seed.*` |
| VP6 movie decode via ffmpeg | `shared/media/vp6_bridge.*` (called from `shared/media/vp6_hooks.cpp`) |
| Loose `.dds` -> `.rx2` conversion ABI | `shared/filesystem/rx2_ffi.h` |
| Menu latency probe | `shared/diagnostics/menu_probe.*` |
| Pro XP / Hockey Shop unlock-all | `shared/gameplay/pro_unlocks.cpp` |
| Fast boot (guest clock speed-up until main menu) | `shared/app/fast_boot.*` |
| Shared WinHTTP session | `online/client/network/http_session.*` |

## Not in this doc

- `online/client/*` (Blaze client side, tunnel, observer, rink feed): [../online/client-online.md](../online/client-online.md), [../online/spectating.md](../online/spectating.md), [../online/gm-connected.md](../online/gm-connected.md).
- `online/client/spectating/spectate_ui.cpp/.h` (host side of the spectator front end): [../online/spectating.md](../online/spectating.md).
- Simulation / netplay hooks, probes, diagnostics (`netplay*.cpp`, `sim_*.cpp`, `det_*.cpp`, other `*_probe.cpp`, `diag_hooks.cpp`, `dev_pad.*`, `dev_watch.*`): [simulation-and-netplay.md](simulation-and-netplay.md), [probes-and-diagnostics.md](probes-and-diagnostics.md).
- The ImGui overlay (F1 menu, chat box, lobby picture drawing, rating card): `shared/renderer/core/nhl_overlay.cpp`, `nhl_chat_overlay.cpp`, `nhl_lobby_pictures.cpp`, `nhl_rating_card.cpp`, `nhl_settings.h`: [../renderer.md](../renderer.md).

---

## 1. `shared/app/nhllegacy_app.h` and `shared/app/main.cpp`

`shared/app/main.cpp` is `REX_DEFINE_APP(nhllegacy, NhllegacyApp::Create)`. All behaviour is in the header-only class `NhllegacyApp : rex::ReXApp` (`shared/app/nhllegacy_app.h`, ~1200 lines). It overrides ReXGlue SDK hooks; the SDK calls them roughly in this order (inferred from the code): `OnConfigurePaths` -> `OnPreSetup` -> (SDK setup, `OnConfigureFonts`, `OnCreateDialogs`) -> `OnPostSetup` -> `OnPreLaunchModule` -> `LaunchModule` ... `OnShutdown`. `OnPostInitLogging` runs once the logger exists.

`NHL_HAVE_VULKAN_BACKEND` is a compile-time define: when absent (stock D3D12-only build) most blocks below are compiled out. The shipped build defines it ([../build-and-sdk.md](../build-and-sdk.md)).

### `OnPreSetup(rex::RuntimeConfig&)`
Runs before the window/GPU exist. In order:
1. `nhl::schedule::Initialize(user_data_root())` (favourite-team schedule worker), `nhl::language::Initialize(...)`, `nhl::branding::StartWelcomeFetch()` (ranked line for the main-menu notification, fetched on a thread while the runtime sets up).
2. `rex_pin_pcores_if_hybrid()` and `rex_request_timer_resolution()` (defined in `shared/performance/cpu_affinity.cpp`; `NHL_PIN_PCORES` default on, `NHL_TIMER_RESOLUTION=0` skips).
3. `nhl::netplay::Init()` (opens the lockstep socket; no-op unless `NHL_NETPLAY`; see [simulation-and-netplay.md](simulation-and-netplay.md)).
4. Renderer choice: if neither `NHL_VK_BACKEND` nor `NHL_VK_BACKEND_OFF` is set, `_putenv_s("NHL_VK_BACKEND","1")` (Vulkan is the default). With `NHL_VK_BACKEND` set, `config.graphics = nhl::graphics::NhlVkGraphicsSystem`; otherwise `NhlD3D12GraphicsSystem` (fallback for GPUs without fragment shader interlock).
5. Vulkan-path cvars and env switches (read once at startup):

| Env var | Effect |
|---|---|
| `NHL_VK_RT_PATH` | render-target path `fbo` (default, host render targets, also sets `execute_unclipped_draw_vs_on_cpu`) or `fsi` (EDRAM emulation) |
| `NHL_CLEAR_PAGE_STATE=1` | turn `clear_memory_page_state` back on (default off for speed) |
| `NHL_VK_PRESENT_IMMEDIATE` | do not prefer mailbox present mode |
| `NHL_VK_NO_VSYNC` | `vsync=false` (otherwise forced on to pace like a console) |
| `NHL_VK_NO_READBACK` | disable resolve readback |
| `NHL_VK_READBACK_MODE` | `readback_resolve` = `full`/`fast`/`some` (default `some`) |
| `NHL_VK_READBACK_MAX_LEN` | size gate for readback, default `3000000` bytes (set with `_putenv_s` if unset; read by the SDK) |
| `NHL_AUDIO_MAXQFRAMES` | `audio_maxqframes`, default 16 on this path (SDK clamps 4-64) |
| `NHL_VK_WINDOW=<w>x<h>` | window size override for test rigs (>= 320x180) |
| `NHL_VK_FULLSCREEN` | 0 windowed, 1 borderless, 2 exclusive fullscreen (only possible when chosen at startup) |
| `NHL_VK_MONITOR` | monitor index |
| `NHL_VK_SS` | supersampling scale (capped at 2; `NHL_VK_SS_ALLOW_UNSAFE=1` lifts the cap to 4, "do NOT ship") |
| `NHL_VK_SHADOW_FILTER`, `NHL_VK_SHADOW_BLUR` | shadow bilinear filter on/off, blur passes 0-4 |
| `NHL_BETA_D3D12_DEBUG`, `NHL_LOG_LEVEL`, `NHL_BACKEND=beta`, `NHL_BETA_PSO_SYNC`, `NHL_BETA_TILED` | D3D12 debug layer, SDK log level, "beta" D3D12 owned-draw experiment options |

   Persisted values (written by the launcher or the F1 overlay into `nhl_enhancements.ini`, read with `nhl::Load*` from `shared/renderer/core/nhl_settings.h`): window size, display mode, monitor, vsync, FPS cap (`nhl::frame_pacing::Configure`, `shared/performance/frame_pacing.*`; `NHL_FPS_CAP` overrides), supersampling, FidelityFX effect (`present_effect`: `bilinear`/FSR/CAS; only if the SDK has `REX_HAS_FIDELITYFX_SDK`), color grade (`present_grade_*`), anisotropic override, FXAA (`swap_post_effect`), shadow filter and softness.
6. Fixed SDK cvars: `protect_zero=false` (the guest reads guest address 8 in `sub_82705510`, the file-registration record walk), `scribble_heap=false` (guest reads unwritten heap), `vsync=true` unless `NHL_VK_NO_VSYNC`, `gpu_allow_invalid_fetch_constants=true`, `render_target_path_d3d12="rov"`, `draw_resolution_scale_x/y=1`, GPU stream trace off.
7. `guide_button=true` so the host can read the Guide/PS button to toggle the overlay.

### `OnConfigurePaths(rex::PathConfig&)`
If `--game_data_root` is empty and a folder `game` exists next to the exe, use it (end-user installs from the packager; dev runs pass the flag explicitly).

### `OnPreLaunchModule()`
`nhl::crash::Install(guest_base)` (section 17), `nhl::dev::StartWatch(guest_base)` (`shared/diagnostics/dev_watch.*`, diagnostics), `nhl::fast_boot::Start()`, then `nhl::mods::ApplyDataPatches(guest_base)` (mods' data patches, [mods.md](mods.md)).

### `OnPostSetup()`
Builds the asset view the guest sees:
1. Window title "RinkSide". Creates `<cache_root>/guest` (the guest's `cache:` scratch).
2. `nhl::shader_seed::Merge(exe folder, cache_root())` before the SDK opens shader storage (Vulkan build).
3. `loose_root = <game_data_root>/_compiled`; `nhl::mods::Scan(<game_data_root>)` reads the player mods and their patches ([mods.md](mods.md)). Removes `<cache>/guest/fe` (older runs wrote there; a scratch folder wins as a whole over the loose file's folder, so generated files go in the generated root instead).
4. `LooseTreeDevice::SetGeneratedRoot(<cache_root>/generated)`, then `nhl::modern::PrepareAssets(loose_root, <game_data_root>/_mods)` and `nhl::branding::PrepareAssets(loose_root, generated)`.
5. If `_compiled` exists: a `UnionDevice("\\CACHE", cache_dir, loose_root, <game_data_root>/_loose_tex)` is registered and symlinked as `cache:`; else a plain writable `HostPathDevice`. Logs `[loose-overlay] mounted ...` or a warning when the loose layer is unavailable (`UnionDevice::lower_active()`).

### `OnConfigureFonts`, `OnCreateDialogs` (Vulkan build)
- Fonts: `NhlChatDialog::AddFont`, `NhlEnhancementsDialog::AddFonts`, `NhlRatingCard::AddIcons`.
- `OnCreateDialogs`: unregisters the SDK developer overlays (`bind_debug_overlay`, `bind_settings`, `bind_console`) unless `NHL_DEV_OVERLAYS=1`; returns early without `NHL_VK_BACKEND`. Creates `chat_overlay_` (`NhlChatDialog`), `rating_card_`, `lobby_pictures_`, `enh_overlay_` (`NhlEnhancementsDialog`: the F1 menu / Guide button). Hands the F1 menu lambdas: controller poll (`poll_pad`; for pad 0 uses `nhl::dev_pad::GetState` when a scripted pad exists), perf snapshot (`nhl::graphics::ReadVkPerf`), exit (`TerminateProcess`, because graceful teardown hangs), display mode / window size setters, the tunable store (`nhllegacy::TunableRuntimeStore`, `shared/gameplay/tunable_runtime.h`, backs the "Engine Tunables" section; built lazily, or after `NHL_DUMP_DELAY_MS` default 12000 ms if `nhl_tunables.json` exists) and the stick-list scan (`nhllegacy::ScanStickList`, writes `stick_list_scan.txt` beside the exe). `WatchExclusiveFullscreen()` is a detached thread that keeps exclusive fullscreen active only while the window is in front. The cursor auto-hides.

### `LaunchModule()` offline modes
Each is selected by an env var and (unless noted) writes a file beside the exe and `TerminateProcess`es without running the game loop. The code that does the work is in the named headers.

| Env var | Does | Output / helper |
|---|---|---|
| `NHL_PGO_DUMP_AFTER=<s>` (PGO builds only, `NHL_PGO_INSTRUMENT`) | play, then flush profile and exit after N s | `__llvm_profile_write_file` |
| `NHL_DUMP_OVERALL_WEIGHTS` | scan mapped image for `gCardOverallWeights_*`, exit | `overall_weights_dump.txt`, `shared/diagnostics/overall_weights_dump.h` |
| `NHL_DUMP_OVERALL_RUNTIME` | boot guest, wait `NHL_DUMP_DELAY_MS` (12000), dump weights, exit | `overall_weights_runtime.txt` |
| `NHL_ANIM_DECODE` | value `scan`: boot, wait (default 300000 ms) for `anim.cba`, scan resident GD records; other value: run the headless decode harness `nhllegacy::RunAnimDecode` (`shared/media/anim_decode.*`) | `anim_scan_report.txt` |
| `NHL_DUMP_IMAGE` | write the decompressed guest image (base `0x82000000`, size `0x1EA0000`) | `guest_image_dump.bin` |
| `NHL_DUMP_TUNABLES` | static tweak-registry catalog from the image (`shared/gameplay/tunable_registry_dump.h`) | `tunable_registry.txt/.json` |
| `NHL_DUMP_TUNABLES_RUNTIME` | boot, wait, dump live tunable values | `tunable_values_runtime.txt/.json`, `tunables_catalog.json` |
| `NHL_REPLAY_XTR=<file.xtr>` | replay a captured GPU frame through the live backend and screenshot it (`tools/replay/src/xtr_player.h`); `NHL_REPLAY_BENCH=<n>` benchmarks the command processor instead | `replay_frame.png` |

Default (no env): `rex::ReXApp::LaunchModule()`.

### `OnShutdown`, `OnPostInitLogging`
`OnShutdown` destroys overlay objects while the ImGui drawer is alive and joins the replay thread. `OnPostInitLogging` sets spdlog flush-on-warn plus a 1 s periodic flush (the SDK's flush per info line costs ~20 us on whichever thread logs; the crash handler flushes on a crash).

Gotchas
- `NHL_VK_BACKEND` is set inside the process by `OnPreSetup`; code elsewhere that checks `std::getenv("NHL_VK_BACKEND")` relies on that.
- Several settings are restart-required (display mode, monitor, vsync, FPS cap, supersampling, FSR/CAS) because the SDK reads them once.
- Never leave generated files in `<cache>/guest/fe`: they hide sibling files (the code removes it at every start).

---

## 2. Loose-file devices: `shared/filesystem/union_device.*`, `shared/filesystem/loose_tree_device.*`, `shared/filesystem/rx2_ffi.h`, `shared/app/fast_boot.*`

Summary: the game opens files as `cache:\<logical path>` and falls back to the `.big` archives under `game:\` on a miss. `UnionDevice` serves `cache:` as upper = writable scratch dir, lower = `LooseTreeDevice` over `<game_data_root>/_compiled` (the extracted loose asset tree). Files only the lower layer has are read-only; creates and writes land in the upper layer. This is how every patch, generated file and texture override reaches the guest without repacking the EA `.big` format (EA "EB\0\3", LZX-compressed, not reversed).

### `shared/filesystem/union_device.h/.cpp`: `nhllegacy::UnionDevice : rex::filesystem::Device`
- Constructor `(mount_path, writable_host_path, readonly_host_path, override_root={})`; members `upper_` (HostPathDevice, writable) and `lower_` (LooseTreeDevice). `Initialize()` fails only if the upper layer fails; the lower layer is best effort (`lower_active()` tells). `ResolvePath()` prefers upper, falls back to lower.
- `NHL_LOOSE_PROBE` (set) logs each distinct path resolved through `UnionDevice::ResolvePath` once, as `[loose-probe] scratch|loose|miss <path>` (which layer answered). Paths the guest opens relative to a directory handle go through `Entry::GetChild` instead and are not logged here.

### `shared/filesystem/loose_tree_device.h/.cpp`: `nhllegacy::LooseTreeDevice`
- Read-only device mirroring `_compiled` into an in-memory entry tree (nodes have children, so `GetChild`/`ResolvePath`/`IterateChildren` all work: the guest opens files relative to a directory handle, which resolves through the entry tree, not `Device::ResolvePath`).
- Overlay roots, first wins (`overlay_roots()`): generated root (`SetGeneratedRoot`, `<cache_root>/generated`, written by `branding::PrepareAssets`), then the player mods (`nhl::mods::FileRoots()`, `<game_data_root>/mods/<name>`, see [mods.md](mods.md)), then `mods_root()` = `<game_data_root>/_mods`. File by file: an overlay file replaces `_compiled/<rel>`, and files only an overlay has are added to the tree. A zero-byte overlay file is ignored (a full-disk write once crashed the game at every start: `_mods/db/nhlng.db`). Counters `g_mods_replaced` / `g_mods_added` are logged once. Each overlay folder is listed once (a stat per file cost ~1 s over ~45,000 files). Entry names are taken as UTF-8 (`Utf8()`), never through `path::string()`, which throws on a character outside the ANSI code page and ended the game at start for such a file under `_mods`.
- Loose texture overrides: `.rx2` with `.dds` under `override_root` (`<game_data_root>/_loose_tex`) are synthesized on `Open` through `rx2ffi_replace_textures` (`BuildSynth`, guarded by `synth_mutex()`; compiled only when `NHLLEGACY_HAVE_RX2FFI`). Two layouts: a folder named with the extension (`<rel>.rx2/<NN>.dds`) or the exporter's stem folder (`<stem>/<NN>_<name>.dds`, or a flat `<stem>.dds` = slot 0). Slot = leading digits of the `.dds` file stem. When `_loose_tex` does not exist at mount, `Initialize` clears `override_root_` and no `.rx2` open probes for it.
- Per-open hooks (host side, in the entry's `Open`):
  - `nhl::observer::OnAssetOpen(path)` (observer menu walk), `nhl::spectate_ui::ServeAsset(path)` (returns bytes for `rsstate.big` / `rscmd_*.big`, [../online/spectating.md](../online/spectating.md)), `nhl::fast_boot::OnAssetOpen(path)`, `nhl::online::OnAssetOpen(path)` (main menu: own roster again), `nhl::menu_probe::Log("open ...")` / `"close ..."`.
  - Arena branding: `.rx2` under `rendering/stadium|jumbotron|icesurface|puck|banner` are served through `nhl::branding::PatchArenaTextures`; files without EA art are remembered and streamed. The patched copy lives while a handle holds it (`weak_ptr`), so a later open patches again; the per-entry state is guarded by one of 64 shared mutexes (`BrandingMutex(entry)`).
  - PlayStation button icons: while a Sony HID game controller is connected (Raw Input, vendor 054C: DualShock 3/4, DualSense; `NHL_BUTTON_ICONS=playstation|xbox|switch` forces), the menus' button icons `fe/ion/external/ion_sports07/platform/proxy/art/<button>.big` are served through `nhl::ps_buttons::Serve` -> `nhl::branding::ControllerButton`: A/B/X/Y become cross/circle/square/triangle, Start/Back/Guide Options/Create/PS (RinkSide's own art, resources 10220-10226), and the game's white LB/RB/LT/RT/LS/RS shapes are relettered L1/R1/L2/R2/L/R (L3/R3 for clicks; resources 10227-10234). Relettering (`Reletter`) erases only the old letters (dark texels grown from the ones enclosed by light shape texels, plus a texel of anti-aliased rim, never the outline within two texels of a see-through one) and refills them with each row's average light shading, so the shape's notches and gradient stay. Each redrawn icon is stored as uncompressed 8888 (`StoreLossless`, pitch rewritten to the 8888 width): re-encoding as DXT5 left block noise on the glyphs. The redrawn file is larger than the one on disk, so the entry reports the served size (`disk_size_` restores the disk's when the game's own icon is served again): with the disk size the game read a cut archive and the front end stopped loading. The D-pad and controller pictures stay. The game keeps a loaded screen's icons, so a controller plugged in later shows from the next screens on. Every UI script imports the `proxy` art (the `xenon` copy is unused). Rig: `tools/e2e/ps_button_icons.ps1`. **Switch labels** (`NHL_BUTTON_ICONS=switch`, the launcher's Switch layout): the four face-button icons keep their own archive (each proxy art file carries its icon's placement in the prompt movie: `a.big` at (86,155), `b.big` at (191,171), so serving another button's archive moved the icon off its prompt and it vanished) and their texture is redrawn with the swapped Xbox picture (`a.big` gets the B art, `b` the A art, `x` the Y art, `y` the X art; redrawn for the native menu like the Xbox art), so the prompt shows the Switch label of the physical button — the bottom button is labelled B, the right A, the left Y, the top X — while the input stays positional (bottom = the game's A). The log shows `[ps-buttons] Switch button icons: A/B and X/Y swapped (bottom B, right A, left Y, top X)` and `[ps-buttons] a: Switch icon (b art)` per icon. The F1 overlay's hints and the join chooser use the Switch labels too (`L / R`, `A Back`; the join chooser's Join/Cancel icons swap).
  - Centre-ice partner logos (every mode, every ice): ad slots 3 and 6 of the ice pieces (`ice_hotspot_0_<id>`, beside the center circle) take ad ids 40 and 42 (Swiss arena ads no NHL rink uses; any other slot holding those ids gets the blank ad), and those files are served through `nhl::branding::IcePartnerLogo`: the Zamboni.gg icon (`shared/assets/branding/zamboni-icon.png`, RCDATA 10217) on id 40, RinkSide's emblem over its name (`rinkside-title.png`) on id 42, each at 3/4 of the decal. With the center line across the screen, slot 3 is the top right ad and slot 6 the bottom left (4 top left, 5 bottom right; rig 2026-12-12). On the 3 on 3 outdoor rink they are laid onto the ice white too. `NHL_ICE_PARTNERS=0` turns them off; `NHL_ICE_PROBE=1` logs each slot's id. See `shared/frontend/ice_partners.cpp`.
  - EASHL 3 on 3 outdoor rink: while that mode is active, the ice decals in `kOutdoorIceDecals` (`ice_hotspot_0_0_cm.rx2`, `ice_hotspot_1_0_cm.rx2`, `centerlogo_510_cm.rx2`) are served through `nhl::branding::OntoOutdoorIce` (opaque, over ice white). See `online/client/match/three_on_three.cpp`.
  - `.vp6` opens set the process env var `NHL_VP6_LAST_OPEN_HOST` to the host path, for the VP6 bridge (section 16).
  - Diagnostics: `NHL_LOG_ASSET_OPENS` (log each loose asset opened), `NHL_TRACE_STICK_OPEN`, `NHL_TRACE_TEXLIB_OPEN` (host call stack when a create-player stick thumbnail / stick texture opens; `shared/diagnostics/stick_caller_trace.h`), `NHL_INJECT_CAPTURE` (hash served slot payloads into `shared/renderer/core/injection_registry.*`), a temporary `.db` open log.

### `shared/filesystem/rx2_ffi.h`
C ABI of the Rust static library `tdb-rx2-ffi` (from `nhl-database-studio/crates/tdb-rx2-ffi`; keep in sync with `crates/tdb-rx2-ffi/src/lib.rs`). `rx2ffi_replace_textures(rx2, overrides[{slot, dds_ptr, dds_len}], &out, &len)` returns a heap buffer to release with `rx2ffi_free`; `rx2ffi_decode_slot` returns the raw tiled payload and an `Rx2SlotInfo` (`format_byte` 0x52 DXT1 / 0x53 DXT3 / 0x54 DXT5 / 0x86 ARGB8888, `xenos_format`, `tiled`). Error codes `kRx2FfiOk` .. `kRx2FfiErrReplace`.

### Front-end presentation

The Vulkan [full-screen menu](../renderer.md#full-screen-front-end) reads `menu_kbm::Boot()` from the existing
asset-open path. `languageselect.big`, `01_legal.big` and `03_pressstart.big` advance the boot presentation.
Leaving the title retains the existing any-button release behavior. The game keeps loading its original menus
under ImGui. `online/client/lobby/lobby_pictures.cpp` publishes a bounded snapshot at the menu frame boundary, independently
of whether player pictures are enabled. The overlay uses the field coordinates and text to follow the game
without injecting any menu commands. On a recognized horizontal menu, `menu_kbm::SetTileNavigation`
lets controller 1 use the horizontal D-pad or dominant left-stick axis to navigate the native vertical
list. Vertical movement and the mouse wheel still work. The shared final input step in `TitleAnyButton`
applies `TileDirection` after title button suppression for both real and scripted pads.

The overlay reads `branding::LoadMenuImage(relative, playstation)` from `fe/ion/` with the same `_mods` preference
as `Source()`. It unpacks the BIG archive, locates XPR2 data by signature, and decodes the image to RGBA.
The overlay decodes Xbox prompts from the original DXT texture. Button bounds respect the movie's
visible rectangle and omit repeated edge pixels with low alpha, retaining one pixel of antialiasing. PlayStation face buttons use the embedded
RGBA artwork directly because the red/blue swap in `StoreLossless` is specific to the guest GPU. Shoulders
and sticks use `Reletter` on decoded pixels. The overlay keys its cache on the icon set from
`ps_buttons::ActiveIcons()` before scheduling a decode, and draws each prompt's proxy art through
`ArtStem` (Switch swaps the face buttons a<->b and x<->y), so a device change can update a visible
prompt. Force a set with `NHL_BUTTON_ICONS=playstation`, `xbox` or `switch` before launch.

The asset-open path remembers the last jersey per club for side selection. Side Select and the team and jersey pickers use the same standalone shirt art as the menu tiles. Missing art leaves text usable.
`branding::LoadClubPortrait` reads the installed `db/nhlng.db` once on an image worker (mods first).
`roster_upgrade::ClubPortraits` uses the existing TDB parser to group portrait IDs by bio team, skaters
first. The six-bit rights field distinguishes the expanded league from a base roster with farm teams
in slots 30 and 31. This is an installed-roster snapshot. Saved roster edits are not reflected in it.
The menu strip no longer draws these portraits or `rinkside-player.png` (resource 10235) behind the
mode pairs: each pair is a plain white panel with every mode's name and line centered in its half.
All overlay graphics are drawn independently of the game's video output.

### `shared/app/fast_boot.h/.cpp`
The native theme runs the guest clock at 4x during startup, pauses acceleration for
language selection and returns to 1x before the music handoff. By default,
`WithTitle` keeps the ice splash visible and calls the native readiness and
`startPressed(0)` handlers in the same guarded transition callback. Controller
one becomes the lead. No input is simulated. Profile creation, language selection
and required sign-in dialogs can still appear. Modded or unknown scripts retain
their own behavior. With `NHL_MENU_SPEED=0`, Press Start remains interactive
and early presses queue until the title accepts input.
`NHL_FAST_BOOT=1` disables acceleration. An explicit value above 1 retains the
test rigs' continuous speed override from module launch to the main menu background.

`PrepareMenuSpeedAssets` hides the stock notices in `01_legal.big` while keeping
the screen-entered event and the short hidden intro movie needed for menu audio.
The native background carries the ice and black logo through this step.
`NHL_MENU_SPEED=0` restores the notices and stock menu waits. Mod-supplied
movies take precedence. When generated assets are reused, a background reader
warms up to 48 MiB of title and main menu files in the OS cache. It never opens
guest handles. The game still loads the profile, roster and online state.

---

## 3. `shared/frontend/branding_assets.cpp` (+ `branding.h`, `menu_speed_assets.inc`, `spectate_ui_assets.inc/.h`)

Summary: generates, at every start (reused when inputs are unchanged), the patched game files that give the menus RinkSide's identity and features. Output goes under `<cache_root>/generated/<same relative path as in _compiled>` and is served by `LooseTreeDevice` over `_compiled`/`_mods`. Source files are read with `Source()`: `<game_data_root>/_mods/<rel>` if present, else `_compiled/<rel>`. 2541 lines; it includes the two `.inc` files inside its anonymous namespace (they reuse `Parse`, `Unpack`, `Pack`, `Repack`, `Source`, `Write` and the Apt assembler).

Public API (`shared/frontend/branding.h`, namespace `nhl::branding`):
- `StartWelcomeFetch()`: if `NHL_PROFILE_NAME` is set, asynchronously calls `nhl::name_tags::LastRankedMessage(user)` (blocking HTTP, 2 s timeout) into `g_ranked_message`.
- `PrepareAssets(compiled_root, writable_cache)`: the driver (below).
- `PatchArenaTextures(rx2, &redrawn)`: arena `.rx2` with EA logos redrawn; null if there are none (or on error, logged).
- `OntoOutdoorIce(rx2)`: ice decal made opaque over ice white (3 on 3 rink).
- `spectate_ui_assets.h`: `SpectateState`, `SpectateStateMovie(state)`, `PrepareSpectateAssets`.

### Generation driver
`PrepareAssets` compares a stamp file `<cache>.inputs` (`InputsStamp`: the exe's size/time, dev env `NHL_BRANDING_SKIP`, `NHL_SPECTATE_UI`, `NHL_MENU_SPEED`, and every input and output file by size and time). Match: "generated files reused (inputs unchanged)" (~2 s saved). Otherwise `remove_all(cache)` and `Generate()`; the stamp is saved even when a step failed (`complete=false` is only logged): every file a step read is in the stamp, so a failing `_mods` archive is retried when it or the exe changes, not at every launch. A failure before any input is read (COM unavailable) is then retried only when the exe or an input changes. Freshness is decided by the stamp alone: an update changes the exe line, which regenerates everything. A second copy of the game on the same install (named mutex `Local\RinkSide-generated-<hash of cache path>`, owned while the files are made) waits up to 60 s for the first copy's generation, then leaves the generated tree and the notification untouched, because the first copy's loose tree recorded their sizes. Otherwise always `WriteNotification` (menu welcome/ranked line; it must be written before the loose tree mounts because the tree records file sizes at mount), `LoadSpectateStateBase`, and the optional `NHL_BRANDING_DUMP=<dir>` arena dump.

`Generate()` steps (each in try/catch; a failure keeps the stock file and sets `complete=false`):
1. Native title (direct startup clears entry 4 and uses the boot ice in entry 2, interactive fallback described here): `fe/ion/game/screens/bootflow/03_pressstart.big` via `WithTitle` (texture entry 4 rebuilt at 1024x1024 from resource 10240 with the native theme or 10205 otherwise, fill scale doubled), and `fe/ion/artassets/pressstart/pressstartlogo.big` via `Replace(... Resource(10202) ...)`.
2. EA intro movie hidden: `fe/ion/external/ion_sports07/fw/main.big` via `WithInvisibleBootMovie` (sets `mcMoviePlayer._alpha = 0` instead of `_visible = true`; the menus' music only starts after a movie plays) and `fe/movies/ntsc/ealogo.vp6` replaced by the contents of `replaywipe.vp6`.
3. `RedrawMenuLogos(root, cache)`: for each entry of `kSlots[]` (`Slot{archive, entry, ArtId, Fit, white, clip, area, fill, grow, lossless}`) redraws the EA art in that XPR2 texture with RinkSide art (`ArtId` = `kEmblem`/`kWordmark`/`kTitle`, decoded from RCDATA resources 10238/10239/10240 with the native theme or 10203/10204/10205 otherwise). Clears the scoreboard corner roundels in `overlay_0/1/17/23/24/27/28/29`. Covers pause menu header, matchup panel, `overlay_33`, loading screens, game info, EASHL art, leaderboard card, ticker footer, boot splash (`rendering/boot/texlib_{0,1,5,6}.rx2`, `Fit::kSplash`), save indicator (`texlib_3.rx2`). `Fit` modes: stretch, contain, clear, plain, panel, backdrop, disc, bare disc, splash.
4. `PrepareSpectateAssets` (after the logos so the scorebug copies exist) and `PrepareMenuSpeedAssets`.
5. `WriteRankIcons` (`fe/ion/artassets/ranks/<rank>.big` for `rookie`, `prospect`, `starter`, `all-star`, `hall of fame` (with spaces) from resources 10206-10210, and `unranked` from the RinkSide logo 10203: 256x256 ARGB movie from a team-logo template) and `WithRankCard` on `fe/ion/game/custom/leaderboardsummarycard/leaderboardplayercard.big`: the Community > Leaderboards player card shows gamertag, W-L, rank "All-Star (#2)", Elo, games played and a rank badge, read by cell position from the Blaze StatsComponent row (`# Player Status Rank Elo W L GP`).
6. `WithRankedPlayerNames` on `fe/ion/game/screens/online/gamesetup/versus/nhlteamselectscreen.big` (`UserDisplayV8` assembles `_UpdateUserDisplay`): `panel[side].txtUserName` shows the server's label (name, Elo/placement) in the rank/role text color published by the Blaze server (`RankedPlayerDisplay` attributes, renamed `RS_displayName`, `RS_nameColor`, `textColor`). Skippable with `NHL_BRANDING_SKIP=teamselect`. See `documentation/online/ranked-team-select-elo.md`.
7. `WithoutAutosaveNotice` on `fe/ion/external/fesaveload/main/saveloadmain.big` (read from `_compiled` directly, not through `Source()`): answers the Xbox autosave "Okay" dialog silently. Skippable with `NHL_BRANDING_SKIP=autosave`.

Not part of `Generate()` (runs from `PrepareAssets` at every start, also when the stamp matched): `WriteNotification` writes `fe/ion/game/components/nhl_proshopnotification.big` via `WithWelcomeMessage` (default text "Welcome to RinkSide!", or the last ranked game line from `StartWelcomeFetch`: a promotion or the Elo change, only if within 7 days). It never waits: if the fetch has not finished, the welcome text is used.

### Spectator assets (`spectate_ui_assets.inc`, `PrepareSpectateAssets`)
Patches (each appends an ActionScript block to an "Apt Data:1:7" movie without moving existing bytes): `fe/ion/online/screens/matchmaking/gamebrowser.big` (`WithLiveGames`, RSLIVE entries), scorebugs `fe/ion/game/overlays/overlay_0.big` / `overlay_27.big` (`WithSpectatingTag`), `onlinepauselimited.big` and `offlinepause.big` (`WithSpectatorMenu`), `fe/ion/external/ion_online/main/zoneonlinemain.big` (`WithWatchRequests`), plus state/command movies under `fe/ion/game/rinkside/` (`rsstate.big`, `rshud.big`, `rscmd_{cam0,cam1,cam2,next,prev,leave,notice}.big`). `NHL_SPECTATE_UI=0` serves stock movies. At runtime `SpectateStateMovie(state)` builds `rsstate.big`, whose action sets `_global.rsSpec`; `online/client/spectating/spectate_ui.cpp` answers it via `ServeAsset`. Full flow: [../online/spectating.md](../online/spectating.md) and `documentation/online/spectate-ui.md`.

### Menu speed (`menu_speed_assets.inc`)
`PrepareMenuSpeedAssets` applies same-length byte patches (`WithScriptEdits`; each pattern must occur exactly once, else the stock file is served): `fe/ion/main.big` `speedMove` 30 -> 10 (background pan after mode changes), `fe/ion/game/screens/blank.big` `gDelayMgr.exec(updateDynamicRatings, 15)` -> 1. `NHL_MENU_SPEED=0` disables. Apt runs ~30 frames/s here, so frame counts are wall time.

### Arena logos
`PatchArenaTextures` matches rasters by FNV-1a hash of their texels (`Fnv1a`) against `kArenaSlots` (helpers `Tile`, `Erase`, `Backdrop`, `Disc`, `Badge`, `Clear`, `Contain`) and `kBoardStrips` (512x2048 dasher-board strips, `PaintBoardStrip`: `CleanBoardStrip` removes all 16 ads but keeps the scuffed board surface, refilling each ad's lettering plus a 3 px margin from the plain surface other ads show at the same texel, shifted to the local brightness of its own ad; then RinkSide wordmark on tiles `kBoardLogoTiles = {0, 8}`, Zamboni.gg partner wordmark (`kZamboni`, resource 10215 `zamboni-wordmark.png`, loaded only by `SharedArt`) on `kBoardPartnerTiles = {4, 12}`) and `kBoardTrims` (the 512x512 plain-board atlas `0x153E4607579F8FA3`, shared by almost every arena: `WarmBoardTrim` warms its light greys to the ad strip's tone so the joints between ad panels do not show as pale blue-grey rectangles). `Rx2Rasters`/`Rx2Raster` walk the RenderWare 4 `.rx2` dictionary. Dev: `NHL_BRANDING_DUMP=<dir>`.

### Format helpers inside the file (useful when editing assets)
`Parse`/`Repack` (EA BIGF wrapper: LE payload length, BE directory words; entries are named by decimal strings, "0" = Apt actions, "1" = constant file), `Unpack`/`Pack` (RefPack `0x10 0xFB`), `Tiled`/`Describe`/`FromFetch`/`Decode`/`Encode`/`EncodeMips` (Xenos tiled DXT1/3/5 and ARGB8888 textures, 16-bit words swapped), `PushAsm` and `Literal` (small Apt assembler for the `1:8` form used by team select), `Resource(id)` and `Art(resource)` (RCDATA, WIC-decoded PNG art). Resource ids: `shared/assets/branding/branding.rc.in` (10202 `secondary.bc3`, 10203 logo, 10204 wordmark, 10205 title, 10206-10210 rank PNGs `rookie`, `prospect`, `starter`, `all-star`, `hall-of-fame`, 10211 mark, 10212-10214 Archivo fonts, 10215 `zamboni-wordmark.png` (board partner logo), 10216 `gm-connected.png` (GM Connected ice logo, `GmcIceLogo`, [online/gm-connected.md](../online/gm-connected.md) 3.3b), 10218 Barlow Condensed Bold, 10219 its OFL license, 10236 title-screen ice logo, 10235 RinkSide player artwork, 10220-10234 PlayStation button art `ps/*.png` from `tools/content/ps_button_art.py`) and `shared/assets/modern-teams/logos.rc.in` (10101+).

Gotchas
- A pattern that fails (game files of another version) is logged `... left stock: <reason>`; nothing crashes.
- The loose tree captures file sizes at mount; do not change generated files afterwards.
- Spectate/branding output is wiped when the stamp changes; do not hand-edit `<cache_root>/generated`.
- UI only; nothing here changes the match simulation.

---

## 4. Modern teams and favourite-team tile

### `shared/frontend/modern_teams.h` (`nhl::modern`)
`kSeattle = 0x70000001`, `kVegas = 0x70000002` are frontend-only virtual team ids (must never reach roster/gameplay APIs). `struct Team{id, art, abbreviation, full_name, short_name, color, secondary}`; `kTeams[]`: Seattle (art 90001), Vegas (90002), Utah Mammoth (real id 22, art 90003). `Find(id)`, `PrepareAssets(compiled_root, writable_cache)`, `ArtReady(id)`.

### `shared/frontend/modern_team_assets.cpp`
`PrepareAssets` builds `fe/ion/artassets/teamlogos/t<art>.big` and `fe/ion/artassets/teamlogosreflection/r<art>.big` from the user's own game files `<compiled_root>/fe/ion/artassets/teamlogos/t0.big` / `.../teamlogosreflection/r0.big` (XPR2 ARGB8888 templates, 256x256 and 256x512; `Logo()` replaces BIG entry "2" with the tiled pixels; the `r` texture's lower half is the mirrored logo fading out), using PNG resources 10101+i (`shared/assets/modern-teams/`, PNG sources rasterized from official SVGs; see `shared/assets/modern-teams/README.md`). The output goes to `<writable_cache>/fe/ion/artassets/teamlogos[reflection]/`, where `writable_cache` is `<game_data_root>/_mods` (passed by `OnPostSetup`), via a `.<pid>.tmp` file + `MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` (the temporary file is deleted when that fails). The logos are rebuilt at every start, but a file already holding the same bytes is not rewritten (`Holds`): the content, not a timestamp, decides freshness. A `ready` bitmask backs `ArtReady`. Logged `[modern-team] prepared ...`. Only the validated layout is accepted (`"unsupported XPR2 logo layout"`).

### `shared/frontend/favorite_schedule.h/.cpp` (`nhl::schedule`)
- `kClubs[32]`: the first 30 are legacy franchise slots (Winnipeg in Atlanta's slot), then SEA and VGK as schedule indices 30 and 31 (translated by `FrontendId` to the virtual ids).
- `Initialize(user_root)` starts a `Service` (jthread worker) with cache dir `<user_root>/nhl-schedule/`. `Request(favorite)` (non-blocking), `Current(favorite)` -> `shared_ptr<const Game{favorite, home, away, start, date "DD/MM HH:MM" local time}>`, only while the game is in the future. `ExtraFavorite()` / `SetExtraFavorite(30|31|-1)` persist in `favorite-choice.txt` in the same dir (the native profile byte cannot hold the extra clubs).
- Fetch: `https://api-web.nhle.com/v1/club-schedule-season/<CLUB>/now` (redirects only to the same host, at most 2; next season derived from `currentSeason`), 3 s timeouts, 2 MB cap; per-team cache `<CLUB>.json` replaced atomically; at most one attempt per club per 900 s; warm-up preloads all 32 clubs. `Select` picks the next game with state `FUT`/`PRE` and `gameScheduleState` `OK`. `NHL_SCHEDULE_OFFLINE=1` disables network.

### `shared/frontend/favorite_team_probe.cpp` (guest hooks, UI only)
Despite the name it is the real bridge, plus `NHL_FAVORITE_TILE_TRACE=1` diagnostics (first 256 events). Design docs: `documentation/game/favorite-team-tile.md`, `documentation/game/modern-favorite-teams.md`.

| Guest function | What it is (per the code comments) | Change |
|---|---|---|
| `sub_82ACF1A8` | ION_GameSetup favourite-tile attribute provider (via `sub_832EFDD0`, provider vtable +0x28) | after the original, if a future game is known for the selected favourite and the art is ready, writes TYPE (0 = regular season), HOME and AWAY team ids and the DATE string into the output with `sub_826EB0E8` (int setter) and `sub_826EB1D8` (string setter); keys `0x8234BA38`, `0x8203C05C`, `0x8203CD54`, `0x8203C6A8` |
| `sub_829F9E18` | native profile byte-setting getter; arg 28 = favourite team | requests the schedule for the selected team (extra favourite wins) and remembers it while inside the provider |
| `sub_82BAC198` | legacy schedule lookup (r3 favourite id, r4 44-byte record) | logging only |
| `sub_826EB0E8`, `sub_826EB1D8` | Apt attribute int / string setters | logging only |
| `sub_82BDB1B0` | frontend attribute provider with the ASSET_ID setter (verified caller `0x82BDB5CC`) | for modern/virtual teams runs the original with a safe native team (0, except Utah = 22), then overrides ASSET_ID (`0x8203CE18`), full name (`0x8203C384`), short name (`0x8203AEC0`), abbreviation (`0x8203CEE8`), colors (`0x8203AC04` TEAM_COLOUR, `0x8203AF44` SECONDARY_COLOUR). Utah: a mod's `t22.big` or roster keeps its logo and names, a roster with its own team-22 colours keeps its colours ([mods.md](mods.md)) |
| `sub_82BD0FE0` | roster ID list getter; the favourite picker uses filter 14 (FILTER_FRANCHISE), sort 0, league 0 | picker call recognized by r4=0, r5=14, r6=0, r7=0 and only when both Seattle and Vegas art are ready; after the original, a 30-team roster's list gets Seattle and Vegas (indices 30, 31) via `sub_826EBA18`. The 32-team roster's list already has them (native teams 30 and 31) but the game stops it at 30 entries in city order, so the clubs it left out are appended instead (Washington 29 and Winnipeg 1). Both arm `favorite_getter_once` |
| `sub_826EBA18` | list append | tracks the picker's count |
| `sub_826F1948` | ION_Profile.GetFavouriteTeamID | for the picker only (consumes `favorite_getter_once`), and only when an extra favourite (Seattle/Vegas) is stored with its art ready, returns that virtual frontend id via `sub_82478EB8` (with the 32-team roster the native team 30 or 31, which its list holds); otherwise runs the original |
| `sub_82A7E588` | favourite setter (its original body also chooses Play Now defaults) | translates Seattle/Vegas to 0 before the original (native-safe), stores the extra choice when called from `0x826F19C8`, requests the schedule |

Gotchas: the native profile always stores a real team; virtual ids exist only in frontend getters. The provider reruns on menu refresh, not continuously while the menu sits idle.

---

## 5. `shared/app/language.h/.cpp` (`nhl::language`)

Remembers the boot language picker choice in `<user_data_root>/language.txt` (a single id 0-7; `kLanguages = 8`). API: `Initialize`, `Remembered()`, `Remember(bool on)` (off = delete the file so the picker returns; on = store the current one; used by the F1 menu "Ask at launch").

Hooks (UI only):
- `sub_826F2EC8` = ION_Platform.GetShowLanguageSelection (the original asks the service, vtable +24 = `sub_82AAD2C8`). If a language is stored, calls the platform's SetLanguage service (`sub_8299F578`, vtable +52, platform object at `0x83D9447C`) and returns Apt false (`0x83D93714`) so the picker is skipped.
- `sub_826F53D0` = ION_Platform.SetLanguage. Reads the argument from the Apt native stack (`0x83D953D8`/`0x83D953E0`, converted with `sub_8247AE78`), runs the original, remembers the pick.

Background: the picker is skipped only on a North American console (`XGetGameRegion` bits 8-15 = 0, `sub_82E54558`); the SDK reports 0xFFFF so it asks every launch, and the game never persists the pick (it only switches the string table `fe\loc\nhl_*.db`).

---

## 6. `shared/profile/profile.cpp` (guest identity)

With `NHL_PROFILE_NAME=<username>` set (or online mode with no name, which uses "Player"), player 1's name and XUID given to the game are the account's; unset, every override passes through to the SDK.
- `Get()` builds a static `Profile{active, name (<= 15 chars), xuid}`. XUID: FNV-1a of the lowercased `NHL_PROFILE_ID` (else the name, <= 15 chars), as `0xE000000000000000 | hash` (offline form; bits 54-55 clear). Online (`nhl::online::Enabled()`): converted with `nhl::online::OnlineXuid(...)` to the Live form the game sends to Blaze at login.
- `UseXuidForContent`: the SDK's `UserProfile::xuid_` (default `0xB13EBABEBABEBABE`; first member, no setter) is overwritten in place so save list/open/delete use the same XUID the game creates saves under.
- Hooks (override SDK entries): `__imp__XamUserGetName`, `__imp__XamUserGetSigninInfo` (xuid at +0, signin state 2 = signed in to Live when online at +0xC, name at +0x18), `__imp__XamUserGetXUID`. Only user index 0.
- Used by: saves per account, Blaze login identity ([../online/client-online.md](../online/client-online.md)), chat sender name (`NHL_PROFILE_NAME`).

### 6.0 Saves that survive the PC going down: `shared/profile/save_guard.h/.cpp` (`nhl::save_guard`)

The SDK writes a save in place and never flushes it, so a PC that goes down (green screen, power) can leave it as zeros or cut short. The game then starts over: favourite team, skill questions, and the EASHL pro, which is in the PROFILE save.
- Every save starts with a 0x2C header whose word at 0x10 is the CRC-32 (zlib, big-endian) of everything from 0x1C on; a save that fails it is damaged.
- As the game closes a save (`sub_830685D0`, XamContentClose) the changed saves and their headers are flushed to the disk and read on that thread (6-17 ms), and a worker keeps the intact ones as `<user data>/last-good-saves/<xuid>/<save>.save` and `.header`. Only that thread may open a save: the game deletes and rewrites the folder between closes, and another thread's open file makes it report the profile as damaged.
- `Initialize` (boot, before the guest) puts back a damaged save from its copy (the damaged one is kept as `.damaged`), and a header that is gone, cut short or all zeros. A profile is also put back when none intact is left: the game gives it a new name at each save, so the newest copy is used and damaged ones without a copy are moved aside. Any other missing save is taken as deleted by the player, and its copy goes too. The copies of the last 3 replaced profiles stay.
- On Mac, the launcher-selected profile supplies the user directory. The game runs save recovery before roster migration and uses `F_FULLFSYNC` for writes, falling back to `fsync` on volumes without drive flush support.
- Log lines: `[save-guard] ...`. Test: `tools/e2e/save_guard_test.ps1`.

### 6.1 Roster saves from before the 32-team roster: `offline/rosters/roster_upgrade.h/.cpp` (`nhl::roster_upgrade`)

The game reads a roster save (`<xuid>/454109EC/00000001/ROSTER <time>/ROSTER <time>`) only when the file is exactly its own size: 0x2C header + section, the section = the roster in memory ("rosters", 2,456,936 bytes on the 32-team roster) + 4. The check runs while the file is read (the read asks for 0x257D98 bytes, caller around `0x83254C68`), before Load Roster (`sub_82BB6F98`). The 32-team roster (`tools/content/bagm32_roster.py`) widened the bio's team rights field (`cPbu.WBbd` 5 -> 6 bits) and gave `nhlschedule` / `nhlfutureschedule` 1,345 rows, so every roster saved before (2,456,120 bytes) showed "<save> appears to be damaged and cannot be used".

- At boot, once the game has set its roster up (`sub_82A14F40` returning to `0x829CD73C`, before a profile signs in and loads its roster), `offline/rosters/save_migration.cpp` `UpgradeOldRosterSaves` exports it (`ExportRosterSave`), then for every roster save under the user data folder whose section is another size: inflates it with the game's own inflate (`sub_82BB6EE0`), and when `IsOlderLayout` (narrower `WBbd`), `UpgradeRoster` rebuilds it on the export's layout, appends the 4 bytes, deflates with the game's own deflate (`sub_82BB6E18`), `Rewrap`s it (both CRCs) and writes it back. The original goes to `<user data>/roster-backups/<xuid>/`. Log: `[roster] <save>: saved before the 32-team roster, upgraded (...)`; every Load Roster logs `[roster] a roster save loaded (<bytes>, version <v>)`.
- `UpgradeRoster`: every table's rows copied field by field onto the game's layout (a widened field keeps its value); `favoriteteamschedule`, `nhlschedule`, `nhlfutureschedule`, `ahlschedule` from the game's roster; the team table's divisions (`uTwO`, `KMGC`, slots 0-61), Seattle's and Vegas's `TxsC` and the farm clubs' rows (234, 235) from the game's roster; then a port of `bagm32_roster.py` `fit_players` (Seattle's and Vegas's players signed with their rights, Coachella Valley and Henderson filled with 2 G, 7 D, 11 F and given lines as team 0's, entry ids renumbered). An old roster often fills its roster entry table (`ulGe`, room 10,879), and free agents need new entries, so then the farm clubs take the AHL clubs' spare players beyond 22, then 21, then 20. A roster that already has players on 234 / 235 (community rosters made those clubs) keeps them, and those holding no NHL rights are signed to Seattle / Vegas on two-way deals.
- The game's load then re-sorts the roster entries and tidies the roster's own inconsistencies (free agents under contract, some lines), as it does for any roster.
- Test: `tools/tests/test_old_roster_upgrade.ps1 -Exe <build> -GameRoot <game with the 32-team roster> -PuckPeak <checkout>` (results in `out/test-old-roster-upgrade`), checks with `tools/content/verify_roster_upgrade.py`.

### 6.2 Roster saves from before a content update: `RefitRoster` (same files)

The game sizes some tables of a roster save from the rows the roster lists, so a roster pack that adds rows changes the save size, and every roster saved before it shows "<save> appears to be damaged and cannot be used". 0.33.12's jersey pack (`tools/content/jersey_pack.py`) did this: `wgjx` (stockteamjerseys) went from 787 to 987 rows, so its room went from 843 to 1043; `vbHh` (stockteamequipmenttable, gear colours) went from 6000 to 6054 rows, so its room went from 6000 to 11880. The section went from 2,697,760 to 2,911,040 bytes.

- At boot, after `ConvertSavesForPwhl`, `save_migration.cpp` `RefitRosterSaves` takes every roster save whose section is not the game's. When `IsOtherRoom` holds (the game's tables and fields, another room; tables are matched by tag, because the game's export lists them in another order than saves written on earlier content: 0.33.11's saves start with `caBZ`, 0.33.13's export with `OEtS`, and 0.33.13 matched by position and left every such save as it was), `RefitRoster` rebuilds the save on the game's export: every table's records byte for byte, with its deleted-row chain (header 0x18..0x1B). The exceptions are `wgjx` and `vbHh`, which are game content and come from the game's roster: the saved copies list the old jerseys, and six Hometown Remix rows now point at the pack's versions. It is then deflated, `Rewrap`ped and written back the way the 32-team upgrade does it, and the original is kept in `roster-backups` (`.2` when that name is taken). Log: `[roster] <save>: saved with other content, upgraded (<old> -> <new> bytes; jerseys and gear colours from the game; ...)`. A save that is still another size is logged as `a roster save of another size (<file> bytes, section <n>, the game's <m>), left as it is: <reason>`, the reason being the first difference `IsOtherRoom` found (table count, a table's tag, record length, fields, or a field's type/offset/bits).
- The PWHL converter (`offline/pwhl/save_convert.cpp`) skips roster saves already at the game's size. Its built-in layout is 0.33.7's (`wgjx` room 843), so otherwise it would reject every roster saved on newer content, every boot.
- Season, Be a GM and Be a Pro saves hold neither table, so this pass doesn't touch them.
- Test: `tools/tests/test_roster_refit.ps1 -Exe <build> -GameRoot <new content> -OldGameRoot <content before> -PuckPeak <checkout>` (results in `out/test-roster-refit`). It makes a save on the old content through the game's own passes, boots on the new content, and checks it with `tools/content/verify_roster_refit.py`. 2026-12-19, 0.33.11 -> 0.33.12 roster packs: PASS.

---

## 7. `online/client/profile/account.h/.cpp` (`nhl::account`)

The player's RinkSide account on the match server ([../servers/matchserver.md](../servers/matchserver.md)). Requires both `NHL_ACCOUNT_TOKEN` (launcher session) and `NHL_MATCH_SERVER` (URL); also reads `NHL_PROFILE_NAME`. `Available()` is true when both are present. HTTP goes through the shared WinHTTP session (`online/client/network/http_session.*`); a `Client` singleton owns a worker thread for queued work (`Post`), and `Call()` records `LastError()` ("signed out: sign in again in the RinkSide launcher" on 401, "can't reach the RinkSide server" on status 0).

| Function | Endpoint / data |
|---|---|
| `RefreshProfile`, `GetProfile` | `GET /api/players/<username>` -> `Profile{username, rank, avatar, rating, placement_played/required, games, wins, losses, draws, goals_for/against, recent[]}` |
| `RefreshFriends`, `GetFriends`, `AddFriend`, `RemoveFriend`, `LastAction`, `Busy` | `GET /api/friends` plus `GET /api/online` -> `Friends{friends, incoming, outgoing, online[]}`; add = `POST /api/friends {username}`, remove = `DELETE /api/friends/<name>` |
| `FetchGlobalChat(after)`, `SendGlobalChat(text)` | `GET /api/chat?after=N`, `POST /api/chat {text}` (not through `Call`, so chat polls never replace the menu's last error) |
| `FetchUpdateNotice(version, platform)` | `GET /api/release?version=..&platform=..` -> `{title, notice}` |
| `FetchOnlinePictures()` | `GET /api/online` -> `{name, avatar, verified}` list |
| `PostLiveScore(json)` | `POST /api/live` |
| `UploadDesyncTrace(data)` | `POST /api/desync` (60 s timeout) |
| `PostNetstats(json)` | `POST /api/netstats` |
| `WaitSpectateRequest(wait_s, &SpectateAsk{id, game_id, mode})`, `AckSpectate(id, result)` | `GET /api/spectate/pending?wait=N` (long poll; 200 / 204 / failure), `POST /api/spectate/ack` |

Blocking functions must be called from their own threads, never the guest or render thread. Consumers: F1 overlay Friends/Profile tabs (`shared/renderer/core/nhl_overlay.cpp`), `chat.cpp`, `lobby_pictures.cpp`, `live_score.cpp`, `online/client/*`.

---

### 7.1 Discord Rich Presence: `online/client/social/discord_presence.h/.cpp` (`nhl::discord_presence`)

The same asset detection also feeds launcher activity. `Start()` launches `RunLauncherActivity` for signed-in
accounts independently of the Discord setting, app id or IPC connection. It polls every 2 s and calls
`account::PostActivity` (`POST /api/activity`) on changes (at most every 5 s), refreshing every 20 s.
The match loading hub (`loadingscreenhub.big`) starts match activity, including practice without a scoreboard;
mode-entry and main-menu assets end the previous match. Scoreboard detection is a fallback with a 90 s grace for hidden
scoreboards. Online games clear the offline report, leaving Blaze in charge. Scoreboard capture stays enabled
for signed-in offline play even with Discord disabled. Without an account or reachable server, no activity can be shared.
See [match server presence](../servers/matchserver.md#presence) for statuses and expiry.


Shows on the player's Discord profile what they are doing: "In the menus" (with the mode once its menus open), or in
a match the mode and `AWAY 2 - 1 HOME · 2nd 12:34`, plus the RinkSide logo and, signed in, the rank badge with name
and rating.

* Transport: the Discord desktop app's IPC pipe `\.\pipe\discord-ipc-0..9` (8-byte header: opcode, length, little
  endian; JSON body). Handshake op 0 `{"v":1,"client_id"}`, then `SET_ACTIVITY` op 1 frames; pings answered, a
  refused activity (`"evt":"ERROR"`) is sent again without pictures. Frames are read only once whole
  (`PeekNamedPipe`), so the thread never blocks on the pipe. No SDK ships with the game. The pipe is opened
  with `SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION`, so a process squatting the name can't impersonate the player.
* Application id: `NHL_DISCORD_APP_ID`, else `account::FetchDiscordAppId()` (GET `/api/discord/app`, the sign-in
  Discord application; works with only `NHL_MATCH_SERVER`), retried with backoff. Pictures are match-server
  addresses (`/rinkside-discord.png`, `/ranks/discord/<rank>.png`: opaque copies, since Discord fills transparent
  corners with white); none without a server.
* Mode: online, `online::OnlineGameMode()` (the joined game's `OSDK_gameMode`) with `EashlRules`, `LobbySession`,
  `ThreeOnThree` (`OnlineModeName`); offline, the last `game\screens\<folder>\...modeentry.big` the guest opened
  (`OnAssetOpen` from `loose_tree_device.cpp`; `ModeForAssetPath`: playnow, pro = Be a Pro, dynasty = Be a GM,
  tournament = Playoffs, shootout, winterclassic, practice, classicmode, cards = Hockey Ultimate Team).
  `nhlmainmenubackground.big` resets it.
* In a match: the scoreboard (`live_score::Shown()`; `live_score::Wanted()` is true while presence is on, so
  offline too) seen within the last 90 s and no main menu since. The elapsed timer starts with the match.
* Rate: polls every 2 s, sends a changed activity at most every 15 s (Discord allows 5 per 20 s), so the clock shown
  can lag by up to 15 s.
* Setting `discord_presence` (default on, read once at launch): F1 > Profile > Show on Discord (Restart);
  `NHL_DISCORD=0|1` overrides. `NHL_DISCORD_LOG=1` logs each activity and Discord's replies.
* Modes without a recognized mode-entry asset show a generic match label.

## 8. `online/client/profile/name_tags.h/.cpp` and `online/client/profile/name_tag_hooks.cpp`

### `name_tags.*` (host)
Fetches a gamertag's rank/role tag style and last ranked result from the match server. Server: `NHL_MATCH_SERVER` (URL), else `https://<NHL_ONLINE_SERVER>`; its own small WinHTTP client (no redirects, 64 KB cap).
- `ForGamertag(name)` -> `optional<Style{color 0xRRGGBB, glow}>`: never blocks; unknown names return nothing and are fetched by a worker (`Directory`, queue limit 16) via `GET /api/players/<name>`, field `tag{color, glow}`. Every name is asked again each minute, so a role or colour changed in the admin dashboard shows in a running game within a minute; the last answer stays up meanwhile. When the server gives no answer (unreachable, timeout, 5xx) the last answer is kept and the name is asked again 30 s later. The log line is written only when a name's style changes.
- `TestStyle()` from `NHL_NAME_TAG_TEST=<rrggbb>[,<rrggbb glow>]`.
- `LastRanked(username, timeout_ms=2000)`: `GET /api/players/<name>/last-ranked` -> `RankedResult{match_id, time, rating, change, rank, rank_before, next_rank, to_next, promoted, forfeit, placement_played/required}` (placement from `/api/players/<name>` while `Unranked`). `LastRankedMessage(username)`: text for the menu notification, only within 7 days ("Promoted to X! Rating N" or "Last ranked game: +N Elo, now R - Rank", plus ", K to <next rank>" when known; capped at 120 chars).

### `name_tag_hooks.cpp` (guest hooks, UI only)
Colors the in-game player indicator labels (gamertags online, names offline) in the tag color, with an optional glow. Only the draw call with return address `0x8365FDC8` is restyled.

| Guest function | What it is | Hook |
|---|---|---|
| `sub_836589C8` | label constant setter used by the indicator draw (tint in r9, four big-endian floats) | when `lr == 0x8365FDC8`: `Restyle` replaces the tint's RGB (alpha = the fade, kept) and flips the label texture's fetch-constant swizzle so glyph coverage takes the tint color; unstyled labels get the original swizzle back (`SetLabelSwizzle`) |
| `sub_8365FC48` | draws each indicator label (header comment) | not hooked; context only |
| `sub_83610A68` | texture bind | records bind context when `lr == 0x8365FDF4` for the glow replay; probe logging |
| `sub_82E302D0` | apply pass | records context at `lr == 0x8365FE08` |
| `sub_82E2CE90` | draw submit | at `lr == 0x8365FE18` with a pending glow, `DrawGlow` replays constants + texture + pass + draw for 2 rings x 8 taps (`kRings` radius 0.016 / 0.008, alpha 0.05 / 0.12) in the glow color, then the real draw lands on top |
| `sub_83665BC0` | indicator record update (record at r3 + 2432 + 24*id; +8 alpha, +12 state, 2 = gamertag; 14 ids) | after the original, a gamertag label whose alpha starts dropping keeps its peak alpha for `NHL_NAME_TAG_HOLD_MS` (default 3000; 0 = game's own fade) |
| `sub_83614068` | name texture owner update | probe only |

Gamertag lookup (`Gamertag()`): the label is a gamertag when `u32[r3+2444+24*id] == 2` and `id < 14`; its text is cached in the name-texture owner `u32[u32[r3+144]+116]` at `owner + 6320 + 17*(bank*6 + slot)`, `slot = u32[owner + 6264 + 4*id]`, `bank = (flattened skater index r28 >= 20)`.

Env: `NHL_NAME_TAG_GLOW=0` (no halo), `NHL_NAME_TAG_PROBE=1` (log labels and texture binds), `NHL_NAME_TAG_SHOTS=1` with `NHL_DEV_PAD` (appends `shot nametag_N_<tag>` commands to the dev pad file; test rigs), `NHL_NAME_TAG_TEST`, `NHL_NAME_TAG_HOLD_MS`.

---

## 9. `online/client/lobby/lobby_pictures.h/.cpp` (`nhl::lobby_pictures`)

Draws players' Discord pictures (or their first letter) beside a name wherever the menus draw a label that is exactly an online RinkSide player's name (or `name [ELO: ...]`); verified players also get a badge on menus (not in a match). The drawing itself is `online/client/ui/nhl_lobby_pictures.cpp`, reading `Current()`.

Guest hooks (UI only):

| Function | What | Hook |
|---|---|---|
| `sub_825AF500` | text field layout creation (r3 = field description: +68 text, +4/+8/+12/+16 box, +56 font size, +20 flags) | records `LayoutInfo` per layout object (`g_layouts`, max 4096) |
| `sub_825AC9D0` | the menus draw a frame | increments a frame counter to tell what is drawn over a name |
| `sub_825AF628` | draw a layout (r3 layout, r4 draw state: 4x4 transform with scale at +0/+20 and translation at +48/+52, color transform at +68: alpha, red, green and blue multipliers in percent) | temporarily shifts the label's x translation (+48) to make room for the picture and restores it after the draw; skips see-through, off-screen or covered labels, and the lobby room's game rows ("Player1's Lobby ...": `IsLobbyRow`) |

Who is a player: `account::FetchOnlinePictures()` every 10 s while signed in, narrowed to names the game received from the Blaze server in the last 30 minutes (`SawNetworkData(data, size)`, called from the socket path in `online/client/network/live_imports.cpp`). Pictures: downloaded only from `https://cdn.discordapp.com/` (<= 2 MB) on this file's own thread, decoded with WIC to `kPicturePixels = 64` square RGBA, kept in memory (`kMaxPictures` 128; at the limit the least recently used picture is dropped first, and online players' pictures are prefetched only while there is room: pictures of labels on screen are fetched on demand). API: `Current()`, `PictureFor(url)`, `PictureForName(name)` (also used by the chat box). Env: `NHL_LOBBY_PICTURES=0` off, `NHL_LOBBY_PICTURES_LOG=1`, `NHL_LOBBY_PICTURES_TEST=[*]<label>[=<url>][,...]` (offline test; `*` = verified, `#rrggbb ` before the label = a leader's name).

A leaderboard leader's name (the first three of a board and period: `/api/online`'s `leaders`, online or not) is drawn by the game itself in their colour with a halo of it: `DrawLeader` multiplies the draw state's red, green and blue, replays the draw 16 times around the text at a low alpha, then draws the text. Black text (a highlighted row) stays black. `LeaderColor(name)` gives the colour to the overlay's own names (player cards, chat). On the ice the same colours come with the name tag (section 8).

---

## 10. `online/client/match/live_score.h/.cpp` (`nhl::live_score`)

Reads the in-game scoreboard and sends it to the match server for the website and launcher game lists (`account::PostLiveScore`, `POST /api/live`).
- Source: the game's own scorebug object, not the overlay's text. The hook of `sub_829B3D70` (`live_score.cpp`; "hide the scorebug?", asked at the start of every update by its only caller, `sub_829BCC18`, with the object in r31) reads the C strings the game hands the overlay: clock +68, period +76, home score +118, away score +182, home team +452, away team +484, while +524 (shown) is 1. `sub_829B7060` refreshes them. It works with any overlay pack or mod. Until 0.33.15 the board was read from the stock overlay's 70.5-wide text boxes as they were drawn; the Classic Broadcast overlays (0.33.12) have none, so no scores, clocks or sides reached the website and launcher, and the forfeit vote and Discord presence had no score either.
- `OnScorebug(row)` parses the texts (`Parse`: team, score, team, score, period, optional clock like `12:34` or `45.3`) into `Board{away, away_score, home, home_score, period, clock}`; a board not updated for 1.5 s is gone (the scorebug is hidden in replays, intermissions and shootouts). A thread `Run` (started on the first board) sends it.
- Sends when the board, side or position changes (at most every 5 s) or the same board every 20 s (so the server knows it is live). Requires `online::Enabled()` and `account::Available()`. The [Mac helper](../macos.md#live-scores-and-player-positions) also requires a joined game.
- `SetSide(side)`: this copy's side in the match (0 home, 1 away, -1 unknown), set by the match setup hook (`sub_83216400` in `online/client/spectating/observer.cpp` on Windows and `shared/app/macos/match.cpp` on Mac; -1 for observers). A mid-match joiner's copy starts as an observer's and gets its side when it takes its position (`JoinerStart` in `online/client/spectating/midjoin.cpp`). Sent as `"side": "home"|"away"` with each board, so the website and launcher can list who plays on which team. `NHL_LIVE_SCORE_LOG=1` also logs `[live-score] side home|away`.
- `SetPosition(pos)`: what this player plays (`C`, `RW`, `LW`, `RD`, `LD`, `G`), sent as `"position"`. `nhl::online::NotePosition` (`lobby_positions.cpp`, at faceoffs until known) finds the local human in the match lineup and the first-line place of the player they are held to; the lineup entry itself is only their join order with Club Rules on. Nobody is held in Versus, HUT and Ranked: no position. Logs `[live-score] position <pos>`. `SetSide` (a new match) forgets it.
- `Wanted()` checks for score logging or an available account. Windows also checks `NHL_RINK_FEED` and Discord presence. `Shown()` exposes the current board (used by `online/client/spectating/rink_feed.cpp` and by `lobby_pictures.cpp`'s in-match check). `NHL_LIVE_SCORE_LOG=1` logs each new score/period (works offline).

---

## 11. Text chat: `online/client/social/chat.h/.cpp`, `online/client/social/chat_hooks.cpp`, `online/client/social/chat_filter.h/.cpp`

Summary: two rooms. **game** = players of the online Blaze game, lobby through match and its post-game screens until this player leaves the game (Blaze relays to whoever is still in it), carried over the game's own Blaze messaging. **global** = every signed-in RinkSide player, via the match server `/api/chat`, closed while a match (offline or online) is loading or being played. The UI box is `online/client/ui/nhl_chat_overlay.cpp` (a tab per room). Nothing is saved; text is never logged (only sender and length). Nothing else is logged, except that the Rust servers post every global line to the Discord webhook when one is set (`documentation/servers/discord-webhook.md`). See also `documentation/online/in-game-chat.md`.

### `online/client/social/chat.h/.cpp` (`nhl::chat`)
- State: `g_messages` (game) and `g_global` (history `kHistory = 50` each), `g_outgoing` (max 8), `g_revision`, per-room counters. Line length `kMaxLength = 96`; `Clean()` keeps printable ASCII only, trims, clamps.
- Rooms: `enum class Room{kNone, kGame, kGlobal}`. `GameOpen()` = chat enabled and (echo mode, or `online::Enabled()` and (connected or a post-game room, `PostGame()`)). `GlobalOpen()` = enabled, `account::Available()` and not `InMatch()`. `InMatch()`: set by `OnAssetOpen` (called from `shared/filesystem/loose_tree_device.cpp`) when `loadingscreenhub.big` opens; cleared when `onlinepostgame.big`, `nhlmainmenubackground.big`, any `modeentry.big`, `endofmode.big` or `dm37_calendar.big` opens, or after 5 min with neither `frame_pacing::InGameplay()` nor a sim A tick (`OnSimTick`, from `det_clock.cpp` `OnATick`: a copy catching up presents no gameplay but still ticks); logs `[chat] match on|over (<why>)`; a match start selects the game tab. `CurrentRoom()` picks the selected tab when open (a new session selects game), starts the global thread, bumps `Revision()` on change. Also `Select`, `Count`, `Available`, `Post(text)` (filter, then game: shown at once and queued; global: queued to the thread), `Recent(room, max)` (hides lines from players muted in `voice`, i.e. F1 > Match), `Revision`.
- Transport side: `TakeOutgoing()`, `Received(from, text)` (filtered again: the peer may run an older build), `SetConnected(bool, game id)` (connected -> not connected clears all messages, except during a match: the game left its Blaze game at the final whistle (it reports and leaves), so the match is over ("match over (the game ended)") and the game room moves to the match server's post-game room for that game id (`PostGame()`); it closes and clears ("post-game room closed (<why>)") on `nhlmainmenubackground.big`, `modeentry.big`, `matchmakingscreen.big`, a new match's loading screen, a new game, or after 15 min), `Clear`, `Connected`, `CanSend`.
- `ServerRoom::Run` threads, one per room kind: the global one polls `FetchGlobalChat(last)` every 2 s (`kPollEvery`) while open (`GlobalOpen()`: not during a match); the post-game one polls `FetchGlobalChat(last, game)` while `PostGame()` is set, into the game room (the player's own lines skipped: `Post` showed them). Each sends its queued lines (`SendGlobalChat(text, game)`, which returns "" or why not; on failure adds the line "Message not sent: <why>": the server's refusal, such as an admin's chat mute with its end, or "can't reach the server"; see [../online/moderation.md](../online/moderation.md)). The global room's first page, and the first one after a match (lines that came while it was closed), is history (zero timestamp, never popped up on screen). A page whose `last` is below the client's (the match server restarted and numbers lines from 1 again) resets `last` to 0, and the next page is taken as history again.
- `UpdateNotice(&title)`: "New game update available" / "The servers restart in N minutes" corner notice. Starts a thread (once) only if `NHL_RINKSIDE_VERSION` is set (the launcher sets it; `NHL_RINKSIDE_PLATFORM`, default `windows`), polling `account::FetchUpdateNotice` every 60 s (`NHL_UPDATE_POLL_S` overrides for test rigs).
- Env: `NHL_CHAT=0` off; `NHL_CHAT_ECHO=1` offline test (box available, each line returns from "Opponent" after 700 ms); `NHL_PROFILE_NAME` local name (default "You").

### `online/client/social/chat_hooks.cpp` (guest hooks; run on the guest thread that services Blaze; the chat itself is not in the simulation)

Lockstep note: the pump hook below also calls `nhl::online::UpdateMatchRules` (`online/client/match/match_rules.cpp`), which decides from the Blaze game's attributes (`OSDK_gameMode`, `ClubRules`, `Ejections`) whether majors bring game misconducts in EASHL. That does change the match simulation; its comments require every copy to decide the same way. See [../online/client-online.md](../online/client-online.md) and [simulation-and-netplay.md](simulation-and-netplay.md). Do not move or reorder that call casually.
Sends and receives game-room text over the game's own Blaze `MessagingComponent`: `sendMessage` with type `'gcht'` (`0x67636874`), text in attribute `0xFF02`; the server forwards it to the game's other players as `NotifyMessage` (server side `online/blazeserver` `MessagingComponent.cs`, see [../servers/blaze.md](../servers/blaze.md)).

| Guest function | What it is | Hook |
|---|---|---|
| `sub_82E972E8` | network pump (called from `sub_83145B10`; checked with `lr == 0x83145B50`) | after the original: `CurrentGame()` (first game in the SDK GameManager registry reached from hub `0x83BFA1BC`: `vcall(hub,192)`, manager at `+1400`, 16-byte entries `{u64 id, game*}` from `u32[gm+452]` to `u32[gm+456]`); then `nhl::voice::SetGame(id)`, `nhl::online::SetInGame`, `nhl::online::UpdateMatchRules(ctx, base, game)` (EASHL: no game misconducts), `nhl::chat::SetConnected`; refreshes the stand-in messaging context from the lobby's `'msgg'` service (`vcall(hub,48,'msgg')`, `+24`); sends up to 4 queued lines per pump via `Send()` |
| `sub_82520218` | SDK messaging component NotifyMessage dispatch (r4 = decoded ServerMessage; payload `u32[m+160]`, TYPE at `+52`, attribute map at `u32[payload+100]` of 16-byte `{key, char*}`, sender name `u32[m+32]`) | for TYPE `'gcht'`: extracts text (`0xFF02`) and sender, calls `chat::Received`, then runs the original with TYPE blanked to 0 (the game's own lobby chat listener `sub_82EAAC50` -> `sub_832C5570` crashed on half torn-down lobby UI), restoring TYPE afterwards |
| `sub_82E84A70` | message factory (slot 8 of the messaging service) | called by `Send`, not hooked |
| `sub_82EB8CF0` | message submit (slot 12) | called with flag 0 (the lobby's own chat sends 2, which asks for the sender's copy; we show our own line at once) |
| `sub_82E755B8`, `sub_82E75548` | reference add / release | called around the send |
| `sub_82E8E5E0` | the lobby's own chat send, the model for `Send` | not hooked |

Scratch guest memory (`SendScratch`, `SystemHeapAlloc(0x480)`): a reply listener whose vtable entries all point to `kDoNothing = 0x825AF4FC`, a stand-in messaging service (only `+24`, the allocation context, is used) and a text buffer (max 0x3FF). The lobby's messaging service is gone during the match, but its allocation context persists once captured.

### Vote kick: `online/client/match/vote_kick.h/.cpp` (`nhl::vote_kick`; UI only)
Online Team Play only (`nhl::online::OnlineTeamPlay()`: `OSDK_gameMode` 3; the server checks again). A vote stays inside one team: a player starts it against a teammate with F1 > Match > **Kick** (only on the Your team rows), or `/kick <gamertag>` / `/votekick <gamertag>` in the chat box (`chat::Post` hands the line to `ChatCommand` before the word filter; never sent as chat). The Blaze server runs it (`online/blazeserver/Components/Blaze/VoteKick.cs`, see [../servers/blaze.md](../servers/blaze.md)): when every other player on the target's team says yes (a team needs 3 players), the relay drops the target as its lag kick does. The server learns each player's side from the copy itself: `SetSide(local)` from the match setup hook (`sub_83216400` in `online/client/spectating/observer.cpp`, where voice gets it too) and `TakeOutgoing` sends `side\t<0|1>` once per game (again after every setup), so a vote can only start once the match has been set up.
- Transport: the chat's `Send` in `chat_hooks.cpp` with type `'vkck'` (`kType`), queued by `TakeOutgoing` (2 per pump); server lines come through the `sub_82520218` hook (TYPE blanked for the game's listeners, as chat) to `Received`. `SetGame(connected, OnlineTeamPlay())` from the pump.
- UI: `DrawVoteKick` in `online/client/ui/nhl_chat_overlay.cpp`, a shooter-style panel at the left edge (36 % down, fixed dark colours) that the target's teammates see, the target too (the other team never gets it) (server vote value 3: "Kick you?", no ballot): VOTE KICK header with seconds left and a draining time bar, "Kick <name>?", "Called by <starter>", the F8 YES row with a yes / needed bar and the F9 NO row (`bind_nhl_vote_yes` / `bind_nhl_vote_no`), the player's own ballot highlighted. Then VOTE PASSED / VOTE FAILED for 6 s (20 s for the player voted out). F1 > Match shows the vote with Yes/No buttons (controller friendly) and a Kick button per teammate. Outcomes and refusals also appear in the game chat room from "RinkSide". A popup with no answer from the server for 35 s closes by itself.
- Env: `NHL_VOTE_KICK_AUTO=yes|no[:seconds]` (test rigs: answer every vote, after that many seconds). E2E: `tools/e2e/three_humans.ps1 -VoteKick yes|no|other` (`yes`/`no`: all three players on one side, Player1 votes on Player3 and Player2 answers; `other`: the default 2 v 1, Player1 tries the other team's Player3 and must be refused).

### Waiting list: `online/client/match/waiting_players.h/.cpp` (`nhl::waiting`; UI only)
Online matches: who everyone is waiting for, by gamertag, in a line in the bottom right corner (`DrawWaiting` in `online/client/ui/nhl_chat_overlay.cpp`: just the names, small shadowed text right-aligned to the corner; no panel or heading; drawn even with chat hidden). A name goes away when that player presses A; this player's own name is amber.
- **WAITING TO SKIP**: in a cutscene (the story barrier's STORYTELLER and PRE_FACEOFF gates: pre-game and period-end stories, goal and stoppage replays; online team games, where the barrier runs). From each gate's readiness call in `online/client/netplay/story_barrier.cpp` (`sub_834D52F8` hook): every valid slot of the staged record that shows In with Busy (still watching) or neither (not there yet). A skip (Busy alone) or the cutscene's own end (In alone) takes the name off. Shown once the wait has lasted 0.75 s (the game often ends a stoppage's presentation for everyone at once). Every copy reads the same record, so everyone sees the same names.
- **WAITING TO RESUME**: after a pause or an intermission, any online mode. The pause flow `sub_829EF0F8` asks `sub_8360DAD8(entries, 4)` (call returning to `0x829EF200`) whether every valid slot resumed, and only once this copy's own entry shows 0x4: the `sub_8360DAD8` hook (story_barrier.cpp) lists the valid slots without 0x4 and leaves the answer alone. So a player sees the list after their own A (before, the pause menu is up).
- Names: slot -> gamertag from the match lineups (`*(gd + 0x68 + 4 x team)`, six 48-byte entries: +0 owner, 0 for this copy's player (slot = `0x83D18BF1`) or `(slot + 1) << 8`, +4 gamertag); an unknown slot shows "Player <n>". Reports come from the sim thread; the UI drops a list not reported for 250 ms.
- Logs: `[waiting] skip|resume: waiting for <slot>=<name> ... (slots <mask> of <valid>)` when the set changes, `[waiting] <kind>: nobody left`. Env: `NHL_WAITING_PLAYERS=0` hides it. E2E: `tools/e2e/three_humans.ps1 -Waiting`.

### Forfeit: `online/client/match/forfeit.h/.cpp` (`nhl::forfeit`; UI only)
Team games on a relay: Online Team Play and EASHL (`OnlineTeamPlay() || OnlineGameMode() == 5`: lobby and matchmade Team Play, EASHL lobbies, Drop-In, 3 on 3, club games; the server checks `OSDK_gameMode` 3 or 5 on a dedicated relay). A player may start a vote from the 2nd period on (the 1st period's clock at 0:00 counts) when their team trails by 3 goals or more, read from the last scoreboard seen (`live_score::Shown()`, kept while it hides) and the side from the match setup (`SetSide`, as vote kick). Four ways in: F1 > Match > **Forfeit** (in every online game; greyed with the reason when not allowed, "only in team games" outside Team Play and EASHL), the F1 footer's **Forfeit** between Resume and Quit game (every online game, on every tab; greyed with the reason on hover), the pause menu's **Forfeit** item just above Exit (the menu builds its rows once, in `gMenuLoadedCb`, which the patched frame now calls after adding its items: in 0.33.0 the call came first, so Forfeit took Exit's row and Exit vanished from every pause menu; [../re/ui-scripts-and-assets.md](../re/ui-scripts-and-assets.md) `WithSpectatorMenu`; text keys `RS_FORFEIT` / `RS_FORFEIT_CONFIRM` from `tools/content/spectate_texts.py`, shipped in the roster pack's text databases: a raw string shows blank there; a confirm "Are you sure you want to start a vote to forfeit?", Yes runs `rscmd_forfeit`, handled by `spectate_ui::Run("forfeit")` before its spectating check; shown only while `rsSpec.ff`, the `SpectateState::forfeit` flag = `forfeit::Get().allowed`), and `/forfeit` or `/ff` in chat. The Blaze server runs the vote (`components/forfeit_vote.rs`, [../servers/blaze.md](../servers/blaze.md)): every human on the starter's team must accept; one decline, a voter leaving or 30 s ends it, and that team waits 60 s for another. The other team never sees the vote. When it passes, the forfeiting team takes the loss and the other team the win (EASHL / Team Play stats), every copy shows the result, and the relay ends the match: the losing side at once, everyone else 8 s later.
- Transport: as vote kick, chat `Send` with type `'frft'` (`kType`), 2 lines per pump after vote kick's; `side\t<0|1>` once per game, `start\t<own>\t<other>\t<period>` (the claim the server checks), `yes`, `no`. Server lines through the same `sub_82520218` hook to `Received`.
- UI: `DrawForfeit` in `online/client/ui/nhl_chat_overlay.cpp`, a panel at the right edge (30 % down; a vote kick has the left): FORFEIT VOTE with seconds left and a draining bar, "<starter> started a forfeit", **F8 ACCEPT** with the yes / needed tally and **F9 DECLINE**. F8/F9 (`bind_nhl_vote_yes` / `bind_nhl_vote_no`, keyboard only) go to a forfeit vote first, then to a vote kick. Then WIN BY FORFEIT / FORFEIT for 20 s, VOTE FAILED for 6 s, or CAN'T FORFEIT with the reason (6 s) when a start is refused. The panel draws even with chat hidden (F6), and nothing about a forfeit goes to chat. F1 > Match has Accept / Decline during a vote. A vote with no word from the server for 35 s closes by itself.
- Env: `NHL_FORFEIT_AUTO=yes|no[:seconds]` (answer every vote), `NHL_FORFEIT_TEST=1` (skip the period and score checks; the claim sent is 0-3 in the 2nd). E2E: `tools/e2e/three_humans.ps1 -Forfeit yes|no|solo` (2 v 1: Player1 starts, Player2 answers, Player3 must not see it; `solo`: Player3 alone on his team, passes at once).

### `online/client/social/chat_filter.h/.cpp`
`Sanitize(text, max_bytes)` keeps only what chat accepts: printable ASCII and Latin-1's accented letters (U+00C0-U+00FF but `×` `÷`, the two-byte UTF-8 `C3 80`-`C3 BF`); other scripts (Cyrillic look-alikes), combining marks, invisible characters (zero-width, soft hyphen, NBSP) and malformed/overlong UTF-8 are dropped, and the clamp never cuts a letter (`chat.cpp`'s `Clean` uses it). `Censor(text)` sanitizes, then replaces banned words with one asterisk per character. Normalization: lowercase; accented letters read as plain (`kPlain`: `é` -> e, `ß` -> ss, `æ` -> ae); look-alikes (0 -> o, 1 / ! / | -> i, 3 -> e, 4 / @ -> a, 5 / $ -> s, 7 -> t); other characters dropped; repeated letters compared as runs (`Runs`); single letters typed with spaces ("f u c k") are joined. Default list `kDefaultWords` with suffix semantics: `word` whole word only, `word*` words starting with it, `word**` anywhere. Extra words, one per line, in `chat_filter.txt` next to the exe. `NextAccent(c, back)` is the chat box's accent key (Up / Down in the box: the letter before the cursor cycles `e é è ê ë`, `a à â á ä ã å`, `c ç`, ... `kCycles`). The macro `NHL_CHAT_FILTER_TEST` builds it without the SDK (`tools/tests/test_chat_filter.cpp`).

---

## 12. Voice chat: `online/client/social/voice.h/.cpp`, `online/client/social/voice_device.h`, `online/client/social/voice_wasapi.cpp` (`nhl::voice`)

Summary: RinkSide's own voice chat, beside (not through) the game's DirtySDK VoIP / XHV stack (guest `0x830DD000-0x830E6000`, left off). Mic -> 48 kHz mono -> 20 ms frames -> Opus (VoIP mode, 24 kb/s, in-band FEC) -> the match server's game tunnel (kinds 10-13) -> other players of the same Blaze game who have voice on -> per-talker jitter buffer and decoder -> mixed into the default output. Nothing is recorded, saved or logged; the mic is open only in a game with voice on.

### Interfaces (`voice.h`)
- Fed from elsewhere: `SetGame(game_id)` (from the pump in `chat_hooks.cpp`), `SetSide(side)` (0/1, from `online/client/spectating/observer.cpp`; EASHL voice is team only and joins once the side is known), `OnTunnelPacket(data, size)` (kind 11 frame or kind 13 roster, from `online/client/network/datagrams.cpp`).
- Read by UI: `GetStatus()` -> `Status{enabled, in_match, side, team_only, active, mic_ok, mic_muted, transmitting, level, problem, members[Member{name, xuid, talking, muted, side, voice}]}`.
- Settings (saved to `nhl_enhancements.ini` through `nhl::SaveSetting`, loaded through `nhl::Load*` from `shared/renderer/core/nhl_settings.h`): `voice` (1/0), `voice_input_device` (Windows friendly name; empty = default), `voice_mode` (0 open mic, 1 push-to-talk), `voice_ptt_key` (VK code, default 0x56 = V), `voice_sensitivity` (0-2), `voice_volume`, `voice_mic_volume` (0-200 %), `voice_muted` (comma-separated lower-case names), `voice_mic_muted` (1/0, written by every `SetMicMuted`, so F7 survives a restart; `NHL_VOICE_MIC_MUTED` overrides it without saving). Accessors: `Enabled/SetEnabled`, `GetMode/SetMode`, `PushToTalkKey/SetPushToTalkKey`, `Sensitivity/SetSensitivity`, `Volume/SetVolume(percent, save)`, `MicVolume/SetMicVolume`, `InputDevices()` (refreshed every ~3 s while asked for), `InputDevice/SetInputDevice` (reopens the mic), `MicMuted/SetMicMuted` (key F7), `SetMuted/IsMuted(name)` (also hides that player's chat), `KeyName(vk)`.

### Implementation (`voice.cpp`)
- Constants: `kFrame = 960` samples (20 ms), `kBitrate = 24000`, `kMaxPayload = 400`, join every 2 s (`kJoinEvery`), joined if the server answered within 6 s (`kJoinAnswerFor`), a talker starts playing with 3 frames buffered, oldest dropped beyond 10 queued, up to 5 lost frames concealed, open-mic hangover 20 frames (400 ms), sensitivity thresholds `{-30, -38, -46}` dBFS (20 ms RMS).
- Tunnel kinds: `kVoiceOut = 10`, `kVoiceIn = 11`, `kJoin = 12`, `kRoster = 13` (server: `online/matchserver` Tunnel, see [../servers/matchserver.md](../servers/matchserver.md)). JOIN body: `u64 game`, a flags byte (1 leaving, 2 voice off = in the match for the players list only, 4 team only), a side byte (255 = everyone). Roster: 18-byte header (status at byte 16: 0 ok, 1 "Start the game from the RinkSide launcher to use voice chat", 2 "Connecting...", 4 "Voice chat turns on when the match starts"; game id at byte 8; count at byte 17), then 26-byte entries `{u64 xuid, char name[16], side, voice}`.
- `Engine` (singleton, never destroyed): service thread (50 ms loop; joins when in a game and the online tunnel is up; reopens failed or missing devices every 3 s, leaving a working one open so incoming voice keeps playing while a missing microphone is retried; a stream on the Windows default device is marked failed when the default changes (`DefaultWatch`, an `IMMNotificationClient`), so voice follows a newly plugged-in headset), capture thread (send side; push-to-talk only while the game window has the keyboard and not while typing in chat), receive path with a `Talker` jitter buffer + Opus decoder (FEC from the next packet), mixer feeding the output.
- Env (testing): `NHL_VOICE=0`, `NHL_VOICE_TONE=<hz>` (sine instead of mic), `NHL_VOICE_DUMP=<file>` (.wav of playback), `NHL_VOICE_STATS=1` (counts every 10 s), `NHL_VOICE_SILENT=1`, `NHL_VOICE_LOOPBACK=1` (offline echo as "Echo"), `NHL_VOICE_MIC_MUTED=<1|profile name>`.
- Depends on `shared/renderer/core/nhl_input_gate.h` (typing / keyboard focus), `shared/renderer/core/nhl_settings.h`, `online/client/network/online.h` (`VoiceTunnel()`, `VoiceSend(kind, body, size)`), libopus.

### `voice_device.h` / `voice_wasapi.cpp`
`Device` interface (`Failed()`), `OpenCapture(name, on_samples, &error)`, `ListCaptureDevices()`, `OpenPlayback(fill, &error)`, `kRate = 48000`. WASAPI shared mode, event driven, one thread per device, 40 ms buffer; converts any mix format (float32 / int16 / int24 / int32, any channel count) to and from 48 kHz mono with a linear `Resampler`; `FindByName` picks the microphone by friendly name (case-insensitive), else the default endpoint.

---

## 13. `shared/input/input_block.cpp` (guest pad poll; the one lockstep-relevant file here)

Overrides the guest import `__imp__XamInputGetState` (guest `0x8398CD6C`) with `NhlXamInputGetState` (registered with `REX_HOOK`); compiled only in the Vulkan build. Per call, in priority order:
1. SDK flag/user handling replicated (user 0xFF or the any-user flag -> user 0).
2. **Netplay first**: `nhl::netplay::GetState(user, ...)` supplies pads 0/1 from the lockstep stream on both machines. It is checked before any local block because a local overlay must not change what the guest sees, or the two simulations diverge. Do not add local gating before this line.
3. Scripted test pad `nhl::dev_pad::GetState` (blocked while the overlay or chat is active, like a real pad), tuned by `nhl::pad_tuning::Apply` like a real one.
4. Real pad via `SystemGetState`, with a per-thread cache (`NHL_INPUT_POLL_MS`, default 4 ms, 0 = every call) so the SDK's SDL driver does not post an event pump to the UI thread on every poll. With `pad_mute_p2` on, pads 1-3 return not connected before the poll; pad 0's answer goes through `nhl::pad_tuning::Apply`, then [keyboard input](#keyboard-input-during-play) merges into that slot.
5. Neutral state (zeroed, controller still reported connected) while `nhl::g_block_guest_input` (F1 overlay open) or `nhl::g_chat_typing` is set, or while `NHL_INPUT_FOCUS=1` and the window is not in front (two-copy local rigs).
6. `TapSpectatorConfirm`: when `nhl::observer::AutoConfirm()`, pad 0 taps A for 150 ms every 1.5 s so a spectator's intermission screens advance; a spectator's pad never reaches the match.
7. `NoteInviteButton`: right-stick press -> `nhl::online::NoteInviteButton()` ("Invite Friends"); a left-stick press on an online game-setup screen when `nhl::online::LeftStickInvites()` -> `OpenInvites()` and the press is removed from the state.
8. `nhl::menu_probe::PadSampled(buttons)` for pad 0 (real-pad path only; a scripted dev pad returns after steps 6-7).

Which physical device is pad 0 is decided in the SDK's SDL driver, not here (`tools/sdk/rexglue-sdl-player-one-slot.patch`): devices take the first free slot in order of arrival, a real gamepad takes slot 0 from a guitar/drum kit/wheel/stick, and a real gamepad's button press takes slot 0 when it is empty, not a real pad, or has not been pressed since it was added. Only user 0 is signed in (`XamUserGetSigninState` and the profile hooks), so a pad at slot 1 or above cannot go online: before this patch, a pad plugged in after start kept its Windows XInput number and came in as player 2 ("error connecting to Xbox servers"). E2E: `tools/e2e/late_controller.ps1`.

`nhl::input_poll::ReuseTicks()` / `Now()` (QueryPerformanceCounter ticks) are exported for other files.

`NhlXamInputSetState` overrides `__imp__XamInputSetState` (guest `0x8398CD7C`): the game's vibration is scaled by `pad_rumble` on a copy (the guest struct is left alone) and sent to the SDK input system; pads 1-3 get not connected with `pad_mute_p2`.

### Keyboard input during play

On Windows and Proton, `NhlEnhancementsDialog::FeedKeys` reads the focused window once per frame.
`frame_pacing::InGameplay()` switches from fixed menu controls to the [Keyboard settings](../renderer.md#keyboard-settings)
bindings. The default layout uses WASD for skating, IJKL for the right stick and the arrows for
the D-pad. Mouse clicks and wheel pulses only work in menus.
Chat, prompts, spectator controls and F1 suppress gameplay keys until release.

`menu_kbm::Feed` publishes both sticks, buttons, triggers and the mode together. `Apply` ignores
a sample from the previous mode and merges current input into user 0 after controller tuning.
Each active keyboard stick replaces both axes of that stick, including its centered axis.
Releasing the keys immediately restores the physical stick. Buttons combine and pressed triggers
reach 255. `StandsIn` reports only user 0 when no pad is connected. This path creates no SDL device.
The [Mac client](../macos.md#standalone-game) samples SDL in `nhl::mac::Keyboard::Update`
and uses the same match bindings and slot merge. Its editor registers only on Controller Settings.

### Advanced controller settings (`shared/input/pad_tuning.h/.cpp`)

Set in the launcher (Settings > Controller > Advanced controller settings), read once at start from `nhl_enhancements.ini`; the idea and curve maths come from RinkStick Pro (an external tool that patched the running process). Keys: `pad_ls_*`/`pad_rs_*` `sens` (x100, 100-300), `antidz` (%, 0-35), `outer` (%, 70-100), `curve` (0 linear, 1 snappy = power 0.65, 2 exponential = power 1.8, 3 s-curve = normalised sigmoid k 6); `pad_remap` (16 output names for A,B,X,Y,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP/DOWN/LEFT/RIGHT; empty = identity); `pad_rumble` (0-100 %); `pad_mute_p2` (1 = pads 1-3 unplugged, also in `NhlXamInputGetCapabilities`).
- Defaults change nothing: a stick, the buttons or the rumble at its defaults is not touched at all (`Apply` returns before reading the state).
- Stick model (radial, direction kept): 5 % physical deadzone, stretch to the outer deadzone, anti-deadzone floor, sensitivity (clamped to 1), curve.
- Remap: each input's value (trigger travel, or 0/255 for a button) goes to its output; a trigger output takes the strongest, a button output is pressed above 30. Guide is kept.
- Netplay: `SampleController` (`online/client/netplay/netplay.cpp`) tunes pad 0 before it goes into the lockstep stream, so both peers see the same tuned pad.
- `NHL_PAD_TUNING_LOG=1` logs each changed pad 0 sample raw -> tuned; a start-up `[pad] advanced controller settings: ...` line lists non-default settings. Test: `tools/e2e/pad_tuning_test.ps1` (game) and `tools/e2e/launcher_controller_test.mjs` (launcher).

### Controller layout (`pad_layout`, launcher Settings > Controller)

The launcher's Controller layout dropdown writes `pad_layout` (`auto`/`xbox`/`switch`/`playstation`/`custom`; empty = default) and forces the game's icon set through `NHL_BUTTON_ICONS` in the game's environment (`launch::game_env`): `xbox`, `switch` or `playstation`; Auto and Custom leave the icons to the game's own Sony detection. **Switch does not remap the input.** The SDK's SDL input driver maps Switch pads positionally (`SDL_GAMEPAD_BUTTON_SOUTH`/`EAST`/`WEST`/`NORTH` from the physical bottom/right/left/top buttons, then `xbutton_lookup` to XInput A/B/X/Y), so the bottom button (labelled B on a Switch pad) is the game's A — continue/select — as it should be. What changes is the prompt art: `NHL_BUTTON_ICONS=switch` makes `ps_buttons::Serve` serve the swapped Xbox pictures (`a<->b`, `x<->y`), so the prompt for the bottom button shows B (the Switch label of the physical button), the right shows A, the left Y and the top X. The launcher's pad picture shows the same labels (Switch: A right, B bottom, X top, Y left) on the CC0 OpenGameArt "8th Gen Console Vector Gamepad Collection" art (Xbox One, DualShock 4, Switch Joy-Con); for Auto it shows the PlayStation art when a Sony pad is connected (`rinkside_core::pad::sony_pad_connected`, the same Raw Input check as `ps_buttons.cpp`) and Xbox art otherwise. **The layout only picks the icon set; `pad_remap` is its own setting and no layout writes or clears it.** Custom is the advanced remap: picking it opens the advanced panel; a manual remap with `pad_layout` unset shows as Custom, and its picture shows the manual remap's output for each face button (bottom A, right B, left X, top Y). `pad_remap` applies to player 1's controller only (pad 0; `pad_tuning::Apply` returns for other pads).

---

## 14. `shared/diagnostics/menu_probe.h/.cpp` (diagnostic; menu latency)

`NHL_MENU_PROBE=1` (writes `menu_probe.txt`) or `=<file>`. Off, each `Log` is a load and a branch. Lines are `"<us> <host tid> <text>"`, flushed every 100 ms by its own thread. Events: `press/release <bit>`, `poll <buttons>`, `tick` (60 Hz frame; logged from `online/client/netplay/det_clock.cpp`), `fe <us>`, `open <since_wait_us> <path>` / `close <path>` (from `loose_tree_device.cpp`), `ion <us>`, `swap ...` and `present ...` (from `shared/renderer/core/nhl_vk_backend.cpp`), `mark...` (`shared/diagnostics/dev_pad.cpp`); `shared/renderer/core/nhl_overlay.cpp` also calls `Log`. `OnWaitReturned()` / `SinceWaitUs()` are fed by `shared/diagnostics/thread_probe.cpp`.

Guest hooks (timing only, UI only): `sub_8299B4A8` = the frontend update (runs the ION scripts' 30 Hz pump and advances Apt movies); `sub_826FBD68` = one ION script runtime step (called by the FE pump `sub_82996650` through the object at `0x83D945B4`, vfn +8, once per 33,333 us). Consumers: `tools/e2e/menu_bench.ps1`, `tools/analysis/menu_bench.py`.

---

## 15. `shared/media/composite_readback.cpp` (render fix; graphics, not simulation)

Fixes helmets, gloves and goalie gear built from the wrong texture. The game builds each equipment texture once: composite state machine `sub_836A3088` (target texture cache `sub_836A2F28`): step 2 resolves EDRAM into a shared TargetTexture (`sub_836214A8`, "EndTiling:AsyncOp"), step 4 the Linearizer (`sub_836213E0`, "Linearizer:QueJobs") reads the pixels from guest memory on the CPU. With `readback_resolve = "some"` (set for speed in `OnPreSetup`) later composites at the same address and length skip the copy back and read stale bytes.

Hooks: `sub_836214A8` -> `ForceFullReadback()` (sets cvar `readback_resolve` to `full` if it was `some`/`fast`; a 5 s watchdog thread restores it); `sub_836213E0` -> `RestoreReadback()` before the original. `NHL_COMPOSITE_READBACK=0` disables. Logs the first 8 events as `[composite-readback]`.

The same window opens at `sub_83621610`, the screenshot resolve, for the EASHL pro's photo. Saving the pro in Edit Pro (`ION_CreatePlayer.SubmitPlayer` -> ScreenshotMsg `{0,8}`) resolves the whole frame (1280x720 32bpp, 3,686,400 B, over the ~3 MB readback size gate `NHL_VK_READBACK_MAX_LEN`) into a capture texture (`sub_8363D750`, LR `0x8363DFF4`), waits for its fence, runs the Linearizer, crops a 256x256 head plus a 268x375 body shot and PNG-encodes them into the PROFILE save (`PROFILETRACKER_MGR_CHUNK`, pro object +51892). The post-game summary and player cards (UI controls `playerhead0/1/2`, screenshot kind 8 at manager+64, sent by `sub_8295DA18`) only decode that saved PNG; pros without a capture show the stock `fe\profile\head0_s.png` / `head0_g.png`. Without the hook the PNG held stale memory (transparent, or white with coloured noise and blocky rows) and stays broken in the save until the pro is saved again. Every caller of `sub_83621610` (`sub_8363D750`, `sub_836244A0`, `sub_836380B0`) runs the Linearizer after the fence, so `RestoreReadback()` closes the window. Logs the first 8 as `[composite-readback] screenshot resolve (caller ...)`. E2E: `tools/e2e/pro_head_test.ps1 -Out <dir>` (Edit Pro save on Player1, extracts the PNGs from the save, PASS when the head's centre is opaque and not white; `-Env NHL_COMPOSITE_READBACK=0` shows the bug).

---

## 16. `shared/media/vp6_bridge.h/.cpp`

For the four supported Classic [replay transitions](broadcast-overlays.md#replay-transitions),
the native theme draws each frame directly and pauses caption visibility
while the wipe covers the picture. The following decoder path handles other movies.

Replaces the decoded pixels of VP6 menu movies with frames decoded by ffmpeg on the host, because the recompiled VP6 decoder has an unfixed VMX128 float IDCT bug (green/black striping; `documentation/archive/vp6-fork-investigation.md`). On by default; `NHL_VP6_BRIDGE=0` turns it off. Falls back to guest frames if ffmpeg or the loose movie files are missing.
- Input: the host path in env `NHL_VP6_LAST_OPEN_HOST` (set by `LooseTreeDevice` on each `.vp6` open) is used first; otherwise the guest path the SDK's `NtCreateFile` exports in `NHL_VP6_LAST_OPEN`; `Vp6BridgeOnMovieSetup()` (called from the movie-setup hook `sub_8277ABB8` in `shared/media/vp6_hooks.cpp`) maps it to a host file under `--game_data_root` and spawns `ffmpeg.exe` (PATH or `NHL_VP6_FFMPEG`) with raw yuv420p to a pipe; a reader thread buffers frames (bounded); respawned at EOF so looping movies keep playing.
- Output: `Vp6BridgePublish(y, u, v, w, h, y_pitch, c_pitch)` (called from the plane-publish hook `sub_8277CC98` after the guest copy) overwrites the ring slot's planes with the next frame, rows written bottom-up (the ring renders flipped). Audio untouched. Log file `vp6_bridge.txt`.
- An ffmpeg run that ends without serving one frame is not respawned ("eof after 0 frames - giving up"), and a missing host file is remembered: the guest's own frames show for that movie. ffmpeg inherits only its stdout pipe and, when inheritable, stderr (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`), never the game's sockets or files. Publishes that underrun before the first frame of a (re)start are counted (`behind`) and that many host frames are dropped once they arrive, so the picture starts in step with the guest's audio; later underruns still show the guest frame once.
- Frame size: the reader only cuts the byte stream into frames once a publish has said how big a frame is (`w*h*3/2`). Movies differ in size (1024x512 menus, 1280x720 attract / EA logo / match-up intro / replay wipe, 896x496, 384x192), so starting a movie resets the size to 0, a size change re-cuts the queued frames from the stream, and a frame whose size is not the publish's is never copied. (Before 2026-11-20 frames cut for a smaller movie were copied as 1280x720 ones: a memcpy read past the frame, `VCRUNTIME140.dll` access violation under `sub_8277CC98` at match start.)

---

## 17. `shared/diagnostics/crash_report.h/.cpp`

`nhl::crash::Install(uint8_t* guest_base)` (called from `OnPreLaunchModule`). Installs an unhandled-exception filter and an `abort()` handler (the runtime's own vectored handlers for guest/graphics memory run first). Writes `logs/crash_<UTC time>.txt` next to the exe: the exception, exe offset and containing guest function, access-violation address (and guest address), thread id/name, registers, and the host call stack where each frame is named after the guest function from the generated `PPCFuncMappings` table (`sub_8351C178+0x1A4`), so a release build without debug info still names the game code. Runs in a crashed process: no heap, no logging library, static 48 KB buffer, `snprintf` and `WriteFile`; the header is written before the stack walk; the log flush is attempted afterwards on another thread for at most 0.5 s. The launcher uploads new crash files to `/api/reports` ([../launcher-and-release.md](../launcher-and-release.md)). The process still dies.

---

## 18. `shared/media/shader_seed.h/.cpp`

`nhl::shader_seed::Merge(seed_dir, cache_root)` (from `OnPostSetup`, Vulkan build, before the SDK opens shader storage). Files `shader_seed.<name>` beside the exe are merged into `<cache_root>/shaders/shareable/<name>` (`<title>.xsh` shaders, `<title>.fsi.vk.xpso` pipelines): copied if the storage file is missing or has a different header (`.xsh` header 8 bytes, `.xpso` 12), otherwise records are appended, unless the storage already holds the seed's records in one piece (then nothing is appended). A marker `<name>.seeded-<seed size>` prevents repeats; it is written only after a successful write, and older `.seeded-*` markers of that file are removed. Avoids a 0.2-0.8 s freeze at the first draw needing each pipeline. Seeds are guest Xenos state (driver independent).

---

## 19. `shared/gameplay/pro_unlocks.cpp` (guest hooks; pro XP and Hockey Shop unlocks)

Everything open for EA SPORTS Hockey League pros and Be A Pro. Constants `kGameStartXp = 500`, `kPoolXp = 2500`. Compiled only in the Vulkan build (`CMakeLists.txt`). The hooks act on pro records, the Edit Attributes screen and shop unlock checks; the code does not say whether any of them is called during the match tick (unknown). They do change what a pro can upgrade and equip (boosts), so the attributes a pro brings into a match differ from stock (inferred); every RinkSide copy runs the same hooks. The equipped-boost check `sub_82958E68` (empties slots holding something locked) also goes through these answers.

| Guest function | What it is | Hook |
|---|---|---|
| `sub_82966270(owner, 1, pro, slot, ...)` | stores a pro; the pro record is 604 bytes at `owner + 0x10000 - 30072 + 4 + 604*slot` (slot -1 = current), XP per category at +568/+572/+576 | for a fresh pro (all three pools 0 before the call, slot index 0..15), each pool the game set to 500 becomes 2500 |
| `sub_82A392B0(level, ?, full, out[3])` | a pro's XP per category (500 base plus per-level XP from `fe/resource_kernel/xp.brk` via `sub_82A5E638`) | after the original: with `full` set, `out[]` is 2500 each (unless r4 == -1, where nothing was written); without it, `out[]` is restored to its values before the call, so a level adds no XP |
| `sub_82ABC138` | Edit Attributes screen fills its XP table | before the original, pools of positions 0..5 (owner pointer at `0x83BC8564`) with any other positive value (< 1,000,000) are set to 2500 |
| `sub_82BC2B48(store, item)` | Hockey Shop: boost / max boost unlocked? (store singleton `0x82BDD2D0`, 163 entries) | replaced: returns 1 for 0..162 |
| `sub_82BC2B98(store, type, slot)` | boost slot unlocked? | replaced: returns 1 |
| `sub_82BC2238(store, item)` | one of the 132 other shop items unlocked? | replaced: returns 1 for 0..131 |

---

## 20. `online/client/network/http_session.h/.cpp`

`nhl::HttpSession()`: the process's single WinHTTP session; connections are kept alive per session so match-server and picture requests reuse TCP+TLS. Never closed; null if WinHTTP is unavailable; callers set timeouts on each request handle. (`name_tags.cpp` and `favorite_schedule.cpp` use their own handles.)

---

## Cross-file data flow (quick reference)

- Launcher sets env (`NHL_ACCOUNT_TOKEN`, `NHL_MATCH_SERVER`, `NHL_PROFILE_NAME`, `NHL_PROFILE_ID`, `NHL_RINKSIDE_VERSION`, `NHL_ONLINE_*`) -> `profile.cpp` (identity), `account.cpp` (HTTP), `chat.cpp` (global room, update notice), `name_tags.cpp` (tag colors, last ranked), `lobby_pictures.cpp` (pictures), `live_score.cpp` (score post).
- Start-up: `OnPostSetup` -> `modern::PrepareAssets` + `branding::PrepareAssets` (-> generated root) -> `UnionDevice` mount -> the guest opens `cache:\fe\...` -> `LooseTreeDevice` serves generated / `_mods` / `_compiled` and fires per-open hooks (`spectate_ui::ServeAsset`, `fast_boot`, `online`, `observer`).
- In a match: `chat_hooks.cpp` pump hook -> `chat::SetConnected`, `voice::SetGame`, `online::SetInGame`; the pad poll hook -> `netplay` stream (lockstep) before overlay blocking.

## Known gaps in this doc
- Not read here (documented in other files if at all): `online/client/spectating/spectate_ui.cpp`, `online/client/*`, `online/client/netplay/netplay*.cpp`, `online/client/netplay/det_*.cpp`, `shared/diagnostics/dev_pad.*`, `shared/diagnostics/dev_watch.*`, `shared/diagnostics/diag_hooks.cpp`, `shared/media/anim_decode.*`, `shared/renderer/core/injection_registry.*`, `shared/runtime/kernel_stubs.cpp`, `shared/performance/frame_pacing.cpp` (only its header was read).
- Internals of the Apt assemblers (`PushAsm`, `Asm`, `AptFile::AddAction`) and the exact `kArenaSlots` rectangles are only summarized; read `shared/frontend/branding_assets.cpp` and `online/client/spectating/spectate_ui_assets.inc` directly (and `documentation/online/spectate-ui.md`, `tools/re/apt_disasm.py`) before changing them.
- The `nhl_enhancements.ini` key schema lives in `shared/renderer/core/nhl_settings.h` (see [../renderer.md](../renderer.md); unknown whether that doc lists every key).
