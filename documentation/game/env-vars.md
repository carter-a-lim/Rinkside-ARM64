# Environment variables (NHL_*) read by the game

Every `NHL_*` name that `offline/`, `online/client/` and `shared/` and `shared/renderer/` read through `std::getenv` (or the small wrappers around it:
`EnvU32` in `online/client/netplay/netplay.cpp`, `Flag` in `online/client/social/chat.cpp`, `Env` in `online/client/netplay/sim_sync_jobs.cpp`, `GetEnvironmentVariableA` in
`shared/media/vp6_bridge.cpp`), with its effect and file. The game reads each variable once, usually into a `static const`, so
set it before launching. Context for the probes is in [probes-and-diagnostics.md](probes-and-diagnostics.md).
`shared/gpu/` (high-cut renderer hooks, outside this doc's scope) has more `NHL_HIGHCUT_*`, `NHL_ANIM_CAPTURE`, `NHL_D3D9_TAP`,
`NHL_DRAW_TAP` names that are not listed here.

## Where is ...

| Concept | Section |
|---|---|
| Convention: what counts as "set" | "Conventions" |
| Launcher-provided variables (identity, server, version) | "Identity, server and launcher" |
| Frame pacing, CPU, input, boot, display | "Performance, pacing and display" |
| Vulkan backend (`NHL_VK_*`) and renderer-level dev toggles | "Vulkan backend" and "Renderer: capture, replay and the D3D12 beta path" |
| Netplay (`NHL_NETPLAY_*`), determinism (`NHL_DET_*`) | "Lockstep netplay and determinism" |
| Online, observer, spectating | "Online, observer and spectating" |
| Audio probes | "Audio and voice" |
| Names that look like env vars but are not | "Not environment variables" |

## Conventions

- "On" depends on the call site; the common patterns are `v && *v && *v != '0'` (set, non-empty, not `0`),
  `std::getenv(name) != nullptr` (any value, even empty, turns it on), and default-ON switches that only the value `0`
  disables. The Effect column says which applies where the code is explicit; otherwise set it to `1`.
- Files named in the last column are repo-relative; `shared/renderer/core/nhl_command_processor.cpp` is abbreviated `cp.cpp`,
  `shared/renderer/core/nhl_vk_backend.cpp` is `vk_backend.cpp`, `shared/app/nhllegacy_app.h` is `app.h`.
- (unknown) means the variable is read but its purpose is not stated near the read.

## Identity, server and launcher

| Env var | Effect | File |
|---|---|---|
| `NHL_PROFILE_NAME` | Display name / player-1 profile name and the Live gamertag base (online XUID derived from it); the launcher passes the account username. Also read by chat, voice, rating card, branding | `shared/profile/profile.cpp`, `online/client/profile/account.cpp`, `online/client/social/chat.cpp`, `shared/frontend/branding_assets.cpp`, `online/client/social/voice.cpp`, `online/client/network/online.cpp`, `online/client/ui/nhl_chat_overlay.cpp`, `online/client/ui/nhl_rating_card.cpp` |
| `NHL_PROFILE_ID` | Stable account name hashed (FNV-1a of the lowercased name) into the profile id, so a username change keeps the profile | `shared/profile/profile.cpp`, `online/client/network/online.cpp` |
| `NHL_MATCH_SERVER` | Match server base URL (launcher passes its configured server); fallback `https://<NHL_ONLINE_SERVER>` for name tags | `online/client/profile/account.cpp`, `online/client/profile/name_tags.cpp`, `online/client/spectating/spectate_remote.cpp` |
| `NHL_ACCOUNT_TOKEN` | Launcher session token; with `NHL_MATCH_SERVER` makes `account::Available()` true | `online/client/profile/account.cpp`, `online/client/spectating/spectate_remote.cpp` |
| `NHL_ONLINE_TICKET` | Launcher game ticket; sent in the tunnel HELLO and as header `X-RinkSide-Ticket` | `online/client/network/online.cpp` |
| `NHL_RINKSIDE_VERSION` | Release version string from the launcher; used by the update check and crash reports (not set = not started by a release launcher) | `online/client/social/chat.cpp`, `shared/diagnostics/crash_report.cpp` |
| `NHL_RINKSIDE_PLATFORM` | Platform tag sent with the update check | `online/client/social/chat.cpp` |
| `NHL_UPDATE_POLL_S` | Dev/test rigs: seconds between update asks instead of 60 | `online/client/social/chat.cpp` |
| `NHL_CHAT` | `0` turns in-game chat off (default on) | `online/client/social/chat.cpp` |
| `NHL_CHAT_ECHO` | `1`: offline test, the chat box is available without an online session | `online/client/social/chat.cpp` |
| `NHL_CHAT_ECHO_LOG` | `1` with `NHL_CHAT_ECHO=1`: each echoed line is logged as shown, hex UTF-8 (`[chat] echo shown <hex>`), for `tools/e2e/chat_accents.ps1`; real chat is never logged | `online/client/social/chat.cpp` |
| `NHL_LOBBY_PICTURES` | `0` turns lobby profile pictures off | `online/client/lobby/lobby_pictures.cpp` |
| `NHL_LOBBY_PICTURES_LOG` | Any: log each name's box, draw state and covered check; the player cards' squares and what covers them | `online/client/lobby/lobby_pictures.cpp` |
| `NHL_KONAMI_LOG` | `1` logs each D-pad / B / A press the Konami code watcher takes in (`[konami] pad <n> pressed <U/D/L/R/B/A>`) | `online/client/profile/konami.cpp` |
| `NHL_SCORER_BG_SHEET` | `1` draws every player card background at once (scorer card + lobby card) and logs their vertex counts | `online/client/ui/nhl_scorer_banner.cpp` |
| `NHL_CARD_BACKGROUNDS` | `0` turns the player card backgrounds on the online player cards off | `online/client/lobby/lobby_pictures.cpp` |
| `NHL_LOBBY_PICTURES_TEST` | `[*][#rrggbb ]<label>[=<picture url>][,...]`: offline test, treat these menu labels as players (`*` = verified, `#rrggbb` = a leaderboard leader's name in that colour) | `online/client/lobby/lobby_pictures.cpp` |
| `NHL_NAME_TAG_TEST` | `<rrggbb>[,<rrggbb>]`: style every indicator label with this colour and optional glow (offline rendering check) | `online/client/profile/name_tags.cpp` |
| `NHL_NAME_TAG_GLOW` | `0` turns the name-tag halo off | `online/client/profile/name_tag_hooks.cpp` |
| `NHL_NAME_TAG_HOLD_MS` | Milliseconds name tags stay before fading (default 3000; 0 = the game's own fade) | `online/client/profile/name_tag_hooks.cpp` |
| `NHL_NAME_TAG_PROBE` | Any: log where name / gamertag label textures are bound | `online/client/profile/name_tag_hooks.cpp` |
| `NHL_NAME_TAG_SHOTS` | Any, with `NHL_DEV_PAD`: appends `shot nametag_N_<tag>` commands to the pad file to screenshot the first frames that draw labels | `online/client/profile/name_tag_hooks.cpp` |
| `NHL_RATING_CARD_TEST` | Any: show the latest counted ranked game's rating card immediately (preview) | `online/client/ui/nhl_rating_card.cpp` |
| `NHL_AFK_SECONDS` | Seconds (120, Online Shootout 40; 20 at least): how long a player may do nothing in online play before a loss, for the rigs | `online/client/match/afk_kick.cpp` |
| `NHL_RATING_CARD_TEST_LINE` | `rating,change[,placement played,placement required[,forfeit 0\|1]]`, several separated by `;`: rank cards for made-up results in turn, without a server, one every `NHL_RATING_CARD_TEST` seconds (at least 10). The ranks follow from the ratings; played < required is still placing, played = required reveals the rank. Every state: `1186,18;1142,-21;1000,0;1688,14;1040,-24,0,0,1;1016,16,1,5;1320,22,5,5;1118,24;1504,19;1289,-22` | `online/client/ui/nhl_rating_card.cpp` |
| `NHL_SCORER_BANNER` | `0`: no EASHL scorer banner | `online/client/match/scorer_banner.cpp` |
| `NHL_SCORER_BANNER_TEST` | `<gamertag>`: a scorer banner for that player every 20 s (preview) | `online/client/match/scorer_banner.cpp` |
| `NHL_SCORER_BANNER_ANYMODE` | `1`: the scorer banner in every mode for any scorer (offline tests show NHL players' names) | `online/client/match/scorer_banner.cpp` |
| `NHL_SCORER_BANNER_LEVEL` | `<n>`: every scorer card shows level n; `cycle`: 1, 20, 40, 60, 80, 100 in turn (badge previews) | `online/client/match/scorer_banner.cpp` |
| `NHL_LEVEL_BADGE_SHEET` | `1`: the overlay draws every tier's level badge in a grid (previews, screenshots) | `online/client/ui/nhl_level_badge.cpp` |
| `NHL_SCORER_BANNER_TEST_SECONDS` | `<n>` (at least 3): seconds between `NHL_SCORER_BANNER_TEST` cards (default 20) | `online/client/match/scorer_banner.cpp` |
| `NHL_SCORER_BANNER_BG` | `<id>`: every scorer card in that background; `cycle`: the next background each card | `online/client/ui/nhl_scorer_backgrounds.cpp` |
| `NHL_SCORER_BANNER_DEBUG` | `1`: a red dot on the scorer's projected head and a green one on the card's anchor (placement checks) | `online/client/ui/nhl_scorer_banner.cpp` |
| `NHL_REFEREE_ANNOUNCEMENTS` | Set to 0 to leave offline penalty presentation unchanged. Enabled by default. | [Referee announcements](referee-announcements.md) |
| `NHL_REFEREE_SIGNAL_REEL` | Set to 1 to show and voice all 28 penalty entries at a single eligible offline stoppage. For presentation testing only. Off by default. | [Signal reel](referee-announcements.md#reviewing-all-28-penalty-entries) |
| `NHL_REFEREE_VOICE` | Set to 0 to disable the referee voice and arena echo while preserving game audio. English calls are on by default. `NHL_MUTE=1` also silences calls. | [Referee announcements](referee-announcements.md) |
| `NHL_CAMERA_OWN_SIDE` | `0`: online matches follow the saved CameraPerspective option again, instead of always looking from behind the player's own team | `online/client/match/camera_side.cpp` |
| `NHL_TEST_CAMERA_PERSPECTIVE` | `<0-4>` (rigs): stands in for the saved CameraPerspective option (0 PreferUp, 1 PreferDown, 2 Alternate, 3 HomeUp, 4 AwayUp) | `online/client/match/camera_side.cpp` |
| `NHL_GOAL_CAM_HOLD` | `<seconds>` (0-5, default 2.8): after an EASHL goal (not Online Team Play) the gameplay camera stays on this long before the celebration close-up; `0`: the game's own cut (about 0.7 s) | `online/client/match/goal_camera.cpp` |
| `NHL_GOAL_CAM_HOLD_ANYMODE` | `1`: that hold in every mode (offline rigs) | `online/client/match/goal_camera.cpp` |
| `NHL_GOAL_CAM_PUSH` | `0`: during the hold the camera does not turn and zoom towards the scorer | `online/client/match/goal_camera.cpp` |
| `NHL_SCORER_CARD_PROGRESS` | `games,wins,goals,assists,points[,level,level_xp,level_next]`: the F1 Profile tab's level row and scorer card picker's challenge progress shown instead of the server's line (tests; what is unlocked still comes from the match server once it answers) | `shared/renderer/core/nhl_overlay.cpp` |
| `NHL_HUD_TEXT_LOG` | Any: log every distinct text a UI field is laid out with (`[hud-text]`, text, box, font), for finding UI text | `online/client/lobby/lobby_pictures.cpp` |
| `NHL_LIVE_SCORE_LOG` | `1`: log each new score or period of the live board (offline too) | `online/client/match/live_score.cpp` |
| `NHL_SCHEDULE_OFFLINE` | `1`: favourite-team schedule fetch is skipped | `shared/frontend/favorite_schedule.cpp` |
| `NHL_FAVORITE_TILE_TRACE` | `1`: favourite-team tile `[favorite-tile]` trace (capped at 256 events) | `shared/frontend/favorite_team_probe.cpp` |
| `NHL_SPECTATE_UI` | `0`: serve the stock movies instead of the spectator front end assets | `shared/frontend/branding_assets.cpp` |
| `NHL_MENU_CLOCK` | `<x>`: guest clock speed while the RinkSide menu covers the native one (default 4, `1` off) | `shared/renderer/core/nhl_overlay.cpp` |
| `NHL_MENU_REPEAT` | `<n>`: frontend update and ION script steps per call while the RinkSide menu covers the native one (default 4, `1` off) | `shared/renderer/core/nhl_overlay.cpp`, `shared/diagnostics/menu_probe.cpp` |
| `NHL_TITLE_PRELOAD` | `0`: the title waits for the player's START instead of taking it for controller 1 and loading the main menu behind the RinkSide title | `shared/input/menu_kbm.cpp` |
| `NHL_MENU_SPEED` | `0`: restore notices, interactive Press Start and stock menu waits | `shared/frontend/branding_assets.cpp`, `shared/frontend/menu_speed_assets.inc` |
| `NHL_NATIVE_MENU_THEME` | Set to `0` to disable the arena scene, matchup styling, menu recoloring, 2× selection art, 4× prompts and ticker, and Vulkan menu FXAA adjustment on the next launch. Enabled by default. | `shared/frontend/native_menu_theme.inc` |
| `NHL_BRANDING_SKIP` | Comma list (e.g. `teamselect,autosave`): leave those archives unpatched | `shared/frontend/branding_assets.cpp` |
| `NHL_BUTTON_ICONS` | `playstation` (or `ps`) / `xbox`: force the menus' button icons; unset, a connected Sony controller decides | `shared/input/ps_buttons.cpp` |
| `NHL_PS_BUTTONS_DUMP` | `<dir>`: also write every button icon file served redrawn for a PlayStation controller there (`tools/e2e/ps_button_icons.ps1`) | `shared/input/ps_buttons.cpp` |
| `NHL_BRANDING_DUMP` | `<dir>`: write every arena file the game would serve redrawn (`PatchArenaTextures`) under that directory | `shared/frontend/branding_assets.cpp` |

## Performance, pacing and display

| Env var | Effect | File |
|---|---|---|
| `NHL_FPS_CAP` | `<fps>` or `-1`: guest frame-rate cap (overrides the saved `fps_cap` setting); `0` = Console (60 fps in play, 30 in menus). A cap is a frame limiter: a late frame is shown as soon as it is ready, not at the next vblank | `shared/performance/frame_pacing.cpp` |
| `NHL_EARLY_VBLANK` | `0` disables firing a guest vblank as soon as a flip is queued when uncapped or frame-limited (default on) | `shared/performance/frame_pacing.cpp` |
| `NHL_FRAME_LIMITER` | `0` caps by the vblank again (a frame that misses its vblank waits a whole extra one; Console = the game's own 60 Hz pacing) instead of the frame limiter (default on) | `shared/performance/frame_pacing.cpp` |
| `NHL_MENU_UNCAPPED` | `1`: uncapped menus run at full uncapped rate (old behaviour) instead of waiting 7 of the 1000 Hz vblanks per frame (~143 fps) | `shared/performance/frame_pacing.cpp` |
| `NHL_GPU_POLL_SLEEP` | `0` keeps the pause-only spin in the D3D GPU wait poll (`sub_827E2BC8`); default spins 50 us then sleeps 100 us between polls | `shared/performance/frame_pacing.cpp` |
| `NHL_PRESENT_AHEAD` | Max guest swaps not yet shown before the command processor waits (default 1, on ARM64 2; minimum 1; the live `ahead=N` token in `NHL_VK_DIAG_FILE` overrides it) | `shared/renderer/core/nhl_present_pacing.h`, `vk_backend.cpp` |
| `NHL_SINGLE_PASS` | Single-pass scene rendering: the game draws the 720p scene twice as 640-wide 2xMSAA halves; default on skips pass B and widens pass A to the full 1280x720 1x surface. `0`/`false`/`no`/`off` disables; the live `sp=0/1` token in `NHL_VK_DIAG_FILE` overrides it | `shared/renderer/core/nhl_vk_backend.cpp`, `nhl_vk_backend.h` |
| `NHL_VK_PASS_TRACE` | `1`: log `[nhl-sp-trace]` (first distinct half-surface register configs) and the 1 Hz `[nhl-sp]` counters | `shared/renderer/core/nhl_vk_backend.cpp` |
| `NHL_PERF_TRACE` | `1`: once a second `[nhl-wait]` (game `WaitForPresenter`), `[vk-paint]` (SDK presenter paint) and `[vk-cp]` (SDK command-processor fence waits). Off by default | `shared/renderer/core/nhl_vk_backend.cpp`, `tools/sdk/rexglue-arm64.patch` |
| `NHL_FRAME_CSV` | `<file>`: one line per frame (`frame,t_ms,frame_ms,draws`), buffered, written once a second | `vk_backend.cpp` |
| `NHL_PIN_PCORES` | `0`/`off`/`false`/`no` disables pinning the process to P-cores on Intel hybrid CPUs (default on) | `shared/performance/cpu_affinity.cpp`, `app.h` |
| `NHL_TIMER_RESOLUTION` | `0` skips the Windows timer-resolution request | `shared/performance/cpu_affinity.cpp`, `app.h` |
| `NHL_FAST_BOOT` | Native default accelerates unattended startup at 4x. Set 1 to disable or >1 for continuous speed until the main menu background opens | `shared/app/fast_boot.cpp` |
| `NHL_NO_TASKBAR_FLASH` | Any non-empty value other than `0` disables online match/loading taskbar flashes | `online/client/match/attention.cpp` |
| `NHL_FREELIST_LOCK` | `global` restores the original allocator atomics. Windows uses the global lock. Mac keeps list operations locked by head. | `shared/runtime/freelist_lock.cpp` |
| `NHL_INPUT_POLL_MS` | Milliseconds a pad poll answer is reused (default 4; 0 = every call) | `shared/input/input_block.cpp` |
| `NHL_PAD_TUNING_LOG` | `1`: log each changed pad 0 sample, raw -> tuned by the advanced controller settings | `shared/input/pad_tuning.cpp` |
| `NHL_INPUT_FOCUS` | `1`: only the copy whose window is in front reads the real controller (two local copies) | `shared/input/input_block.cpp`, `shared/diagnostics/dev_pad.cpp` |
| `NHL_COMPOSITE_SYNC_SHADERS` | `0` keeps the SDK's async shader compiler on during equipment composites (by default it is off from each composite's target texture to its Linearizer, so a cold pipeline cache cannot bake an empty, black gear texture; renderer.md 3.3) | `shared/media/composite_readback.cpp` |
| `NHL_COMPOSITE_READBACK` | `0` disables the helmet/glove composite fix that forces `readback_resolve=full` during equipment composites | `shared/media/composite_readback.cpp` |
| `NHL_CAM_LOCK` | `0` disables the camera director lock | `shared/gameplay/camera_director_lock.cpp` |
| `NHL_SO_CAM_ORIG` | Any: keep the game's own shootout-camera orientation (comparison) | `shared/gameplay/shootout_camera.cpp` |
| `NHL_CAM_SPRING` | `0`: the follow cameras' spring as the game has it, which depends on the frame rate (comparison) | `shared/gameplay/camera_spring.cpp` |
| `NHL_AUDIO_MAXQFRAMES` | Audio queue depth in frames (default 16 on the Vulkan path; SDK clamps 4-64) | `app.h` |
| `NHL_DISCORD` | `0`/`1`: Discord Rich Presence off/on, over the `discord_presence` setting | `online/client/social/discord_presence.cpp` |
| `NHL_DISCORD_APP_ID` | Discord application id for Rich Presence (else asked from the match server, `/api/discord/app`) | `online/client/social/discord_presence.cpp` |
| `NHL_DISCORD_LOG` | `1`: log each Rich Presence activity and Discord's replies (`[discord]`) | `online/client/social/discord_presence.cpp` |
| `NHL_DEV_OVERLAYS` | `1` keeps the SDK developer overlays (F3 debug, F4 settings, backtick console) and shows the overlay's Developer page | `app.h`, `shared/renderer/core/nhl_overlay.cpp` |
| `NHL_CPU_SAMPLE` / `NHL_CPU_SAMPLE_SECONDS` / `NHL_CPU_SAMPLE_STACKS` / `NHL_CPU_SAMPLE_TRIGGER` | Built-in CPU sampler (delay s / window s, default 20 / stack thread names, default `GPU Commands` / start when the reported fps stays below `<fps>` for two consecutive seconds in gameplay instead of the delay, and stop early once fps recovers above 1.5x the trigger) | `shared/diagnostics/cpu_sampler.cpp` |
| `NHL_PGO_DUMP_AFTER` | PGO builds only (`NHL_PGO_INSTRUMENT`): seconds, then write the profile and hard exit | `app.h` |
| `NHL_PGO_DUMP_FILE` | PGO builds only: write the profile and hard exit once this file exists (`tools/e2e/pgo_capture.ps1`) | `app.h` |

### SDK thread affinity (no variable needed)

`REX_IGNORE_THREAD_AFFINITIES` is the SDK's env mapping of the
`ignore_thread_affinities` cvar (`third_party/rexglue-sdk/src/system/xthread.cpp`).
Upstream defaults it to `true`, so `XThread::SetActiveCpu` skips
`set_affinity_mask(1 << cpu_index)` and every guest thread is free to land on
one host CPU - on the ARM64 port that was a periodic match stall (all 11,994
in-gap ETW samples on one CPU, 1.00 core of 12). `tools/sdk/rexglue-arm64.patch`
flips the default to `false`, so guest threads are pinned one per host CPU
(CPUs 0-5) there with nothing to set. On x64 `rexglue-x64-free-threads.patch` keeps it `true`: pinned, a
Ryzen 7950X3D ran at 234 instead of 448 fps and 7 of 12 matches froze for 50 to
590 ms, against 0 of 9 (2026-12-27).

## Vulkan backend

`NHL_VK_BACKEND` is defaulted to `1` in `OnPreSetup` of `app.h` unless it or `NHL_VK_BACKEND_OFF` is set (`_putenv_s`).

| Env var | Effect | File |
|---|---|---|
| `NHL_OFFICIALS_STRIDES` | Directory with local forward and backward referee stride files. The Mac test packager can copy them into the app. At runtime the wrapper defaults to the app's `Contents/Resources/officials` folder. Omit for release builds. | `shared/renderer/core/officials_vk.inl`, `tools/build/macos/package.sh` |
| `NHL_OFFICIALS_TRACE` | Log crew positions, faceoff assignments, native zone and offside flags, pending penalty, reporting referee, shot attempt mode, arm weights and replay keys every 10 rendered frames when present. For referee announcements, log the arm joints during holding, hooking and slashing. Also log source and rendered ankle heights once per live key during the first six seconds after a draw. | `shared/renderer/core/officials_vk.inl` |
| `NHL_FOUR_OFFICIALS` | Local Vulkan or Mac Metal presentation, including online games. At launch `0` selects one referee and `1` selects four officials, overriding the officials bit of `NHL_PERF_HIDE` or the saved setting (`four_officials`, off by default). | `shared/performance/perf_mode.cpp` |
| `NHL_VK_BACKEND` | Selects the Vulkan graphics system (`NhlVkGraphicsSystem`); default on; also gates the enhancements overlay | `app.h` |
| `NHL_DIRECT_RENDERER` | `1` draws with the [direct renderer](../renderer-direct.md) instead of the shipping one (off by default; falls back if the card lacks a feature) | `nhl_direct_backend.cpp` |
| `NHL_DIRECT_SHADERS` | Folder for the direct renderer's saved shaders and pipelines (default `direct_shaders`) | `nhl_direct_backend.cpp` |
| `NHL_DIRECT_PREPARE` | `0`: the direct renderer does not make the shaders of earlier launches and of its list ready at start (comparison) | `nhl_direct_backend.cpp` |
| `NHL_VK_BACKEND_OFF` | `1` forces the legacy D3D12 path (GPUs without fragment shader interlock) | `app.h` |
| `NHL_VK_RT_PATH` | `fbo` (default, host render targets) or `fsi` (EDRAM emulation via fragment shader interlock); `fsi` skips `execute_unclipped_draw_vs_on_cpu` | `app.h` |
| `NHL_CLEAR_PAGE_STATE` | `1` turns the frame-end page-state refresh back on (`clear_memory_page_state`; default off) | `app.h` |
| `NHL_VK_NO_VSYNC` | Any: vsync off (uncapped present; perf measurement) | `app.h` |
| `NHL_VK_PRESENT_IMMEDIATE` | Any: do not prefer mailbox present mode (restores immediate for A/B) | `app.h` |
| `NHL_VK_NO_READBACK` | Any: disable the resolve readback fix (A/B) | `app.h` |
| `NHL_VK_READBACK_MODE` | `full`, `fast` or `some` (default `some`) for `readback_resolve` | `app.h` |
| `NHL_VK_READBACK_DUMP_DIR` | Test aid: the SDK writes each equipment composite readback (while `readback_resolve_ignore_size_gate` is on) to `<dir>/rbNNNN_<addr>_f<fmt>_p<pitch>_h<height>.bin`, tiled guest bytes; read by `tools/e2e/composite_readback_compare.py` | `tools/sdk/rexglue-vk-resolution-scale-1-5x.patch` |
| `NHL_VK_READBACK_MAX_LEN` | Byte threshold for the size-gated readback (defaulted to 3000000 by `_putenv_s`; 0 disables the gate); honoured by the SDK | `app.h` |
| `NHL_VK_DIRECT_RESOLVE_CHECK` | Any: every direct resolve also takes the old path and is compared on the GPU (slow; `[nhl-direct-resolve]`, renderer.md section 3.4) | SDK `render_target_cache.cpp` |
| `NHL_VK_DEPTH_FORWARD_CHECK` | Any: the depth buffer behind each forwarded clear is read and compared (slow; `[nhl-depth-forward]`) | SDK `render_target_cache.cpp` |
| `NHL_VK_WINDOW` | `<w>x<h>`: window size for test rigs, whatever the launcher saved | `app.h` |
| `NHL_MUTE` | `1`: silence to the speakers (SDK `audio_mute`, voice output marked silent); the game's audio still runs and is timed as usual. Every script that starts the game sets it unless already set (`NHL_MUTE=0` to hear test copies) | `app.h`, `voice_wasapi.cpp` |
| `NHL_HEADLESS` | `1`: the window is cloaked by DWM (still composed and painted, so the overlay and presents run as usual; off-screen windows are never painted), has no taskbar button and is never activated (`WH_CBT` and `WH_CALLWNDPROCRET` hooks installed before the SDK creates it). For pad-driven rigs: scripts that bring the game to the front for keyboard input do not work with it | `headless.cpp` |
| `NHL_VK_FULLSCREEN` | `0` windowed, `1` borderless, `2` fullscreen | `app.h` |
| `NHL_VK_MONITOR` | Monitor index | `app.h` |
| `NHL_VK_SS` | Internal-resolution supersampling scale (overrides the saved setting; cap 2, or 3 = 4K with `NHL_DIRECT_RENDERER`); `1.5` = 1080p render (1.5x) | `app.h` |
| `NHL_VK_SS_ALLOW_UNSAFE` | Any: lift the 2x supersampling cap to 4 (developers only; >4 GB buffer fault) | `app.h` |
| `NHL_VK_SHADOW_FILTER` | `1`/`t`/`T` on: bilinear shadow filtering (overrides saved setting) | `app.h` |
| `NHL_VK_SHADOW_BLUR` | Extra depth blur passes 0-4 (overrides saved setting) | `app.h` |
| `NHL_VK_DIAG_FILE` | `<path>`: re-read draw experiments about once a second; tokens `addr=<hex> dims=<w>x<h> blend alphatest dxt3 noatoc log perf=<bits> crowd=<0..2> sp=0/1 ahead=N` (`sp` overrides `NHL_SINGLE_PASS`, `ahead` overrides `NHL_PRESENT_AHEAD`) | `vk_backend.cpp` |
| `NHL_VK_DRAWLOG` | Any: per-frame counts of draws enabling alpha-test and diagnostic inventory (enables `diag_active_`) | `vk_backend.cpp` |
| `NHL_VK_SKIP_DXT3` | Any: skip DXT3 draws (experiment) | `vk_backend.cpp` |
| `NHL_VK_SKIP_ALPHATEST` | Any: skip alpha-test draws (experiment) | `vk_backend.cpp` |
| `NHL_VK_SKIP_BLEND` | Any: skip blended draws (experiment) | `vk_backend.cpp` |
| `NHL_VK_SKIP_ADDR` | `<hex>`: skip draws binding that texture address | `vk_backend.cpp` |
| `NHL_VK_NET_SKIP` | Any: skip the "net" target (DXT3 drawn with alpha-to-coverage, or the draw binding `NHL_VK_NET_ADDR`) | `vk_backend.cpp` |
| `NHL_VK_NET_NOBLEND` | Any: draw the net target without blending | `vk_backend.cpp` |
| `NHL_VK_NET_ADDR` | `<hex>` net texture address (default `0x191CB000`) | `vk_backend.cpp` |
| `NHL_VK_NET_REF` | Float: alpha-test reference override for the net | `vk_backend.cpp` |
| `NHL_VK_NET_FORCE_AT` | Float: force alpha-test with this reference on the net | `vk_backend.cpp` |
| `NHL_VK_NO_ATOC_FIX` | Any: disable the alpha-to-coverage emulation (the rink net renders opaque on the FSI path without it; default fix on) | `vk_backend.cpp` |
| `NHL_VK_ATOC_REF` | Float cutoff for the alpha-to-coverage emulation (default 0.5) | `vk_backend.cpp` |
| `NHL_HOTKEY_CAPTURE` | `1`: F9 toggles a streaming GPU capture into `gpu_trace/scene_NN/<title>_stream.xtr` | `cp.cpp`, `vk_backend.cpp` |

## Lockstep netplay and determinism

See [simulation-and-netplay.md](simulation-and-netplay.md) for the design. Netplay is off unless `NHL_NETPLAY` is set.

| Env var | Effect | File |
|---|---|---|
| `NHL_NETPLAY` | `host` (listen) or `join:<ip>` | `online/client/netplay/netplay.cpp`, `online/client/netplay/netplay_hooks.cpp`, `app.h` |
| `NHL_NETPLAY_PORT` | UDP port (default 47700) | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_DELAY` | Input delay in frames (default 3) | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_HASH_EVERY` | Desync check period in frames (default 60, 0 = off) | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_HASH_RANGES` | Hex guest ranges `begin-end,...` to hash (default all but the `0x7xxxxxxx` thread stacks) | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_HASH_FROM` / `NHL_NETPLAY_HASH_TO` | Limit checks (and dumps) to a frame window | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_DUMP` | Any: write per-64 KiB page hashes on every check | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_RAW` | Hex ranges: write raw bytes on every check | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_CLOCK` | `quantized` (default), `strict`, `loose`, `off`: how guest time derives from the frame number | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_FPS` | Guest frames per second of virtual time (default 30, clamped 1-60) | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_PAD` | `none` (idle pad) or `replay:<file>` (feed a recording) | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_RECORD` | `<file>`: append `frame buttons lt rt lx ly rx ry` per frame | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_POLL_LOG` | Any: log every guest pad poll as run-length records | `online/client/netplay/netplay.cpp` |
| `NHL_NETPLAY_SHOT_EVERY` | `<n>`: every n frames write the presented image | `online/client/netplay/netplay.cpp` |
| `NHL_DET_RNGSEED` | `<u32>`: pin the guest RNG boot seed (hook of `sub_82775F68`); also `shared/diagnostics/dev_bench_seed.cpp` mentions it | `online/client/netplay/netplay_hooks.cpp` |
| `NHL_DEV_BENCHSEED` | `<u32>`: re-seed the main RNG every A tick so benchmarks replay the same match | `shared/diagnostics/dev_bench_seed.cpp`, `shared/diagnostics/dev_pad.cpp`, `online/client/diagnostics/probe.h` |
| `NHL_DET_TICKCLOCK` | `1`: force guest ns stopwatch to sim ticks; `0`: force off. Default off (online-by-default deferred pending live-observer tick rebase). | `online/client/netplay/det_clock.cpp` |
| `NHL_SCRIPT_CLOCK_MATCH_RESET` | `0`: the script clock keeps its state across matches, as before 0.31.2 (rig contrast) | `online/client/netplay/det_clock.cpp` |
| `NHL_TEST_SCRIPT_HISTORY` | Rig only: the first match load sees the script clock and stream index of a copy that had played a match to `<index>` | `online/client/netplay/det_clock.cpp` |
| `NHL_DET_SCRIPTCLOCK` | `0` forces off; any other non-empty value forces the ScriptsManager-only stream-index clock on. Default enabled with `NHL_ONLINE`, but applied only while the active input queue is the OCUQ. Other queues keep wall time. Explicit `1` forces the old unconditional behavior (diagnostic; can freeze presentations). | `online/client/netplay/det_clock.cpp` |
| `NHL_DET_CAMGATE` | `1`/`0` forces the cut-in camera input gate on/off (default on when `NHL_ONLINE` is set) | `online/client/netplay/sim_camera_gate.cpp`, `shared/gameplay/camera_director_lock.cpp`, `online/client/spectating/observer.cpp` |
| `NHL_CAMGATE_RELEASE` | `0` turns off the cut-in gate's shared release (on by default in online team games: the gate opens once every copy's own camera has ended the cut-in) | `online/client/netplay/sim_camera_gate.cpp` |
| `NHL_DET_SIMRNG` | `0` disables per-A-tick re-seeding of the main RNG in online matches (default on online) | `online/client/netplay/sim_rng.cpp` |
| `NHL_DET_SYNCJOBS` | `1`: run every EA::Jobs job kicked inside a live sim pass on the sim thread | `online/client/netplay/sim_sync_jobs.cpp` |
| `NHL_DET_PASS_TIMER` | `1`: log sim-pass wall time and sim-thread CPU cycles | `online/client/netplay/sim_sync_jobs.cpp` |
| `NHL_DEV_PAD` | `<command file>`: scripted pad 0 (commands in [probes-and-diagnostics.md](probes-and-diagnostics.md)); the game takes the file by renaming it to `<file>.taken` and deletes that | `shared/diagnostics/dev_pad.cpp` |
| `NHL_DEV_PAD2` | `<command file>`: scripted pad 1, a second controller on this PC (same commands as `NHL_DEV_PAD`) | `shared/diagnostics/dev_pad.cpp` |
| `NHL_DEV_PAD_REAL` | `1`: merge the real controller back in with the scripted pad | `shared/diagnostics/dev_pad.cpp`, `online/client/spectating/observer_walk.cpp` |
| `NHL_OT_TEST_PENALTY` | Any: overtime starts as if the away team took a penalty (test) | `shared/gameplay/overtime.cpp` |
| `NHL_OT_TEST_START` | Any: play with the overtime strength from the first time lines are chosen (test) | `shared/gameplay/overtime.cpp` |
| `NHL_3V3_TRACE` | `1`: log each 3 on 3 line set and each change of who is on the ice and in the box (`[3v3] ice:`); in Club Rules off Team Play lobby sessions `[lines] ice:` from the team's on-ice slots, on a change and every 1200 A ticks | `shared/gameplay/overtime.cpp` |
| `NHL_3V3_TEST_PENALTIES` | `<team><team>...` (0 home, 1 away): call a minor at each of the next stoppages (test). `<team>:<n>` calls it on roster skater `n` (a human's or a CPU's); `g<team>` is a power-play goal by that team in live play (`sub_8331AB60(team, 1)`: the other team's shortest penalty ends) | `shared/gameplay/overtime.cpp` |
| `NHL_3V3_TEST_LIVE` | `1`: the live-play `NHL_3V3_TEST_PENALTIES` events (`g<team>` goals) in any offline match, not only 3v3 / Team Play lines (`tools/e2e/pwhl_check.ps1`). Ignored in an online game | `shared/gameplay/overtime.cpp` |
| `NHL_PWHL_RULES` | `<mask>` (1 Jailbreak, 2 No Escape, 4 high-sticking the puck): plays those PWHL rules whatever Play Now sent (dev/rigs). Still offline only: no effect in an online game, netplay or spectating. Each rule action logs `[pwhl] rule ...` | `offline/pwhl/pwhl.cpp` |
| `NHL_3V3_TEST_GAP` | Ticks of penalty clock between test penalties (default 1200) | `shared/gameplay/overtime.cpp` |
| `NHL_3V3_TEST_ROSTER` | Roster skater index to call test penalties on | `shared/gameplay/overtime.cpp` |
| `NHL_3V3_TEST_DELAYED` | `1`: call the `NHL_3V3_TEST_PENALTIES` in live play (a delayed penalty, boxed at its whistle) instead of at stoppages; also in Club Rules off Team Play lobby sessions | `shared/gameplay/overtime.cpp` |
| `NHL_ANIM_BLEND_TRACE` | Set to `1` to sample four normal blends on either platform. Compare the descriptor count at load with the count at blend entry. Anomalies log separately even when this variable is unset. | `shared/gameplay/animation_blend.cpp` |
| `NHL_ANIM_GUARD` | `0` turns off the skater animation-object guard: a skater left with no animation object at a faceoff placement (sub_83355BE8; seen in an online HUT game after a forced test `end`) gets the normal one instead of crashing every copy at guest 0x0. Logs `[anim-guard]` (first 8) | `shared/gameplay/anim_object_guard.cpp` |
| `NHL_3V3_TEST_SECONDS` | Length of EASHL 3 on 3 penalties in game-clock seconds instead of 60 (test: overlapping penalties) | `shared/gameplay/overtime.cpp` |
| `NHL_3V3` | `1` forces EASHL 3 on 3 mode (dev, any mode) | `online/client/match/three_on_three.cpp`, `online/client/network/online.h` |
| `NHL_COOP_VERSUS` | `0` turns co-op Play a Friend off (both friends on one side vs the CPU) | `online/client/match/match_rules.cpp` `CoopVersus` |
| `NHL_3V3_OUTDOOR_ICE` | `0` turns off the outdoor-ice behaviour of 3 on 3 (`ThreeOnThreeOutdoorIce()`; its details are (unknown) here) | `online/client/match/three_on_three.cpp` |

## Online, observer and spectating

See [../online/client-online.md](../online/client-online.md) and [../online/spectating.md](../online/spectating.md).

| Env var | Effect | File |
|---|---|---|
| `NHL_ONLINE` | Any: enable native online (everything else inert otherwise) | `online/client/network/online.cpp`, `shared/diagnostics/crash_report.cpp`, `shared/profile/profile.cpp`, `online/client/netplay/sim_camera_gate.cpp`, `online/client/netplay/sim_rng.cpp`, `online/client/spectating/spectate_remote.cpp` |
| `NHL_ONLINE_SERVER` | Blaze server host (IPv4 or name); every `*.ea.com` lookup resolves here (default 127.0.0.1) | `online/client/network/online.cpp`, `online/client/profile/name_tags.cpp` |
| `NHL_ONLINE_IP` | This console's address as peers see it (two local copies use 127.0.0.2 / 127.0.0.3) | `online/client/network/online.cpp`, `online/client/spectating/c1_capture.cpp`, `online/client/spectating/observer_feed.cpp` |
| `NHL_ONLINE_TRACE` | `1`: log network/Live diagnostics; `2` includes per-packet calls | `online/client/network/online.cpp` |
| `NHL_ONLINE_TUNNEL` | `<host>:<port>` of the server's game tunnel; peer traffic goes through it | `online/client/network/online.cpp` |
| `NHL_ONLINE_FRIENDS` | Dev/test: `Name1,Name2` shown online as friends | `online/client/social/friends_invites.cpp` |
| `NHL_FIND_STRING` | Dev: `<text>` logs where the game image holds that text | `online/client/network/xnet.cpp` |
| `NHL_TUNNEL_DUMP` | `1`: log the first packets of each ProtoTunnel virtual connection (hook `sub_82595D48`) | `online/client/network/datagrams.cpp` |
| `NHL_PROBE` | `1`: Phase 0B probe build (press latency, sim CPU per tick, fine digest per confirmed tick, stats upload) | `online/client/diagnostics/probe.cpp`, `online/client/diagnostics/probe_digest.cpp`, `online/client/spectating/c1.h`, `online/client/spectating/observer.cpp` |
| `NHL_PROBE_DUMP_RANGE` | `<from>:<to>` with `NHL_PROBE=1`: writes the probe's memory areas at every record in that range (`probe_dump_*.bin`) | `online/client/diagnostics/probe_digest.cpp` |
| `NHL_PROBE_DUMP_RIG` | `1` with a dump range: every 8th record also each dumped skater's animation rig | `online/client/diagnostics/probe_digest.cpp` |
| `NHL_PROBE_STATICS` | `1`: after each faceoff's restore the game's global data and what it points at go to `probe_statics_<pid>.bin`, for `tools/analysis/statics_diff.py`. Slow; rigs only | `online/client/diagnostics/probe_digest.cpp` |
| `NHL_PROBE_INPUT_TRACE` | `1` with `NHL_PROBE=1`: first 32 live A ticks per match log game time, index, main-RNG hash and raw OCUQ input record; off by default | `online/client/diagnostics/probe_digest.cpp` |
| `NHL_C1_AGREE` | `0` turns off faceoff agreement (default on) | `online/client/spectating/c1_capture.cpp` |
| `NHL_JOIN_LINES` | `0` leaves each copy its own lines and lineup manager at a faceoff instead of the checkpoint's (default on; rigs) | `online/client/spectating/team_lines.cpp` |
| `NHL_TEST_JOIN_OPENING` | Rig only, `1`: a joining copy sets its match up as if there were no checkpoint yet, as one that joins before the first faceoff does | `online/client/spectating/observer.cpp` |
| `NHL_JOIN_TEAMS` | `0`: a copy that joins before the first faceoff does not wait for the players' two teams (default on; rigs) | `online/client/spectating/team_records.cpp` |
| `NHL_C1_DIR` | Directory for C1 faceoff checkpoint files | `online/client/spectating/c1_capture.cpp`, `online/client/spectating/observer_join.cpp` |
| `NHL_C1_TEST_SKEW` | `<hexaddr>[:<hexmask>]`: test skew of the gameplay LCG at a tick | `online/client/spectating/c1_capture.cpp` |
| `NHL_LIVE_JOIN` | `0` turns off the observer's live join at a faceoff (default on) | `online/client/spectating/observer_join.cpp` |
| `NHL_OBSERVER` | `1`: this copy is an observer (spectator copy) | `online/client/observer*.cpp`, `online/client/spectating/spectate_remote.cpp` |
| `NHL_OBSERVER_MODE` | `teamplay` (default), `versus`, `hut`: menu path the observer walks | `online/client/spectating/observer_session.cpp`, `observer_walk.cpp`, `observer_versus.cpp`, `observer.h` |
| `NHL_OBSERVER_TOKEN` | Token from Blaze's mint call | `online/client/spectating/observer_session.cpp`, `observer_walk.cpp`, `rink_feed.cpp` |
| `NHL_OBSERVER_STREAM` | `<ip:port>` of the relay's observer TCP port | `online/client/spectating/observer_session.cpp`, `observer_feed.cpp` |
| `NHL_VERSUS_REPEAT` | `0` turns the Versus relay repeat off (on by default; read once, this copy's setting) | `online/client/spectating/observer_versus.cpp`, `versus_repeat.cpp` |
| `NHL_VERSUS_PACE` | `0` turns the Versus/HUT relay send clock fix off (on by default; this copy's setting only, not Sim) | `online/client/netplay/versus_pace.cpp` |
| `NHL_TEAM_FULL_RATE` | `0`: matches of 9-12 players send inputs every 66 ms again instead of 30 times a second (on by default; this copy's setting only, not Sim) | `online/client/netplay/team_rate.cpp` |
| `NHL_TEAM_PHASE` | `0`: team matches send inputs every 32 ms again instead of in step with the relay's tick (on by default; this copy's setting only, not Sim) | `online/client/netplay/team_rate.cpp` |
| `NHL_TEAM_SLOW_TEST` | Set (rig only): a team match of any size chooses the 66 ms input timer of more than 8 players; with `NHL_TEAM_FULL_RATE=0` it then sends 15 inputs a second | `online/client/netplay/team_rate.cpp` |
| `NHL_DIRECT` | `0`: no direct path to the other player (no direct socket; Blaze then keeps the game server); `force`: game traffic goes direct whenever the direct pings answer, faster or not (rigs on one PC) | `online/client/network/direct_path.cpp` |
| `NHL_VERSUS_PHASE` | `0`: Versus/HUT inputs go out every 34 ms again instead of in step with the relay's tick (on by default; this copy's setting only, not Sim) | `online/client/netplay/versus_phase.cpp` |
| `NHL_DIRECT_LAG` | Rigs: `<ms>[,<jitter ms>]` added to every packet the direct socket receives | `online/client/network/direct_path.cpp` |
| `NHL_DIRECT_CUT_AFTER` | Rigs: `<s>` drops every direct packet both ways once direct game traffic has gone on for that long (the fallback to the tunnel) | `online/client/network/direct_path.cpp` |
| `NHL_RINK_FEED` | Match server base URL: observer copy also posts the live rink (puck sampling) | `online/client/spectating/rink_feed.cpp`, `online/client/match/live_score.cpp` |
| `NHL_RINK_FEED_KEY` | Key for the rink feed | `online/client/spectating/rink_feed.cpp` |
| `NHL_RINK_FEED_SCALE` | Float multiplier for every rink coordinate (default 1; e.g. 0.3048 if the units turn out to be feet) | `online/client/spectating/rink_feed.cpp` |
| `NHL_LOBBY_POSITIONS` | `0` turns off lineup position assignment and the Club Rules on goalie correction (the lineup is still logged) | `online/client/lobby/lobby_positions.cpp` |
| `NHL_HOLD_GOALIE` | `0` leaves a Team Play team's starting goalie byte as the game data has it (default: one that is not 18/19 is set to 18 before the controller pass) | `online/client/lobby/lobby_positions.cpp` |
| `NHL_TEST_DROP_FIRST_DATAGRAM` | Rig only: `1` loses the first packet a mid-match joiner sends, so the match starts for it a second late | `online/client/network/datagrams.cpp` |
| `NHL_TEST_MOVIE_STUCK` | Rig only: `1` treats every closing movie as one whose decoder never gets its picture buffer | `shared/media/movie_shutdown.cpp` |
| `NHL_TEST_TEAM_GOALIE` | Rig only: team 1's starting goalie byte is first set to this + the last number of `NHL_ONLINE_IP` (a different wrong goalie per copy) | `online/client/lobby/lobby_positions.cpp` |
| `NHL_SERVICE_GUARD` | `0` turns off the rebuild of a null front-end service (u32[0x83B6DD58]) | `shared/frontend/service_guard.cpp` |
| `NHL_TEST_NULL_SERVICE` | Rig only: `1` empties the front-end service slot when Versus team select first asks for it | `shared/frontend/service_guard.cpp` |
| `NHL_TEST_NULL_CONTAINER` | Rig only: the n-th sub_828C20F8 component lookup sees a null container | `online/client/match/component_guards.cpp` |
| `NHL_CONTAINER_GUARD` | `0` runs the component lookups sub_828C2048 / sub_828C20A0 / sub_828C2150 unguarded | `online/client/match/component_guards.cpp` |
| `NHL_TEST_NULL_CONTAINER_SIBLING` | Rig only: the n-th call to any of sub_828C2048 / 20A0 / 2150 sees a null container (guard off: the container is really cleared) | `online/client/match/component_guards.cpp` |
| `NHL_CAREER_INIT_GUARD` | `0` runs sub_82A4DC78 as the game has it (a career set-up may start again inside itself) | `offline/franchise/career_init_guard.cpp` |
| `NHL_TEST_CAREER_INIT_ZERO` | Rig only: `1` clears the career set-up byte inside a set-up, so the guard's no-recursion path runs | `offline/franchise/career_init_guard.cpp` |
| `NHL_GUARD_PATCHES` | `0` runs the original game functions in place of the guarded copies (sites 1-4, `shared/runtime/guard_patched.gen.cpp`) and the series-query guard (site 5) | `shared/runtime/guard_patches.cpp` |
| `NHL_TEST_GUARD_SITE` | Rig only: `<site>[:<n>]` the n-th pass through guard site 1-8 takes the guard's path (see documentation/investigations/2026-12-04/index.md and 2026-12-14/index.md) | `shared/runtime/guard_patches.cpp` |
| `NHL_TEST_NEW_DRAFT` | Rig only: `1` runs a new Entry Draft (sub_82B77480 + sub_82B741E8) at the first league event of a 32-team league | `online/client/gm-connected/gmc_fixes.cpp` |
| `NHL_TEST_CPU_DRAFT` | Rig only, with `NHL_TEST_NEW_DRAFT`: then runs the draft day's CPU draft (sub_82B6F488: board set-up and 7 x 32 picks); see documentation/investigations/2026-12-08/index.md | `online/client/gm-connected/gmc_fixes.cpp` |
| `NHL_QM_SLOT_GUARD` | `0` lets QueueManager messages for a slot past 11 through (sub_8313E540) | `online/client/diagnostics/probe.cpp` |
| `NHL_TEST_QM_BAD_SLOT` | Rig only: the n-th received input message (type 3/4) also comes through with slot -1 and must be dropped (guard off: the real one gets slot -1, the reports' crash) | `online/client/diagnostics/probe.cpp` |
| `NHL_TEST_FANTASY_CANARY` | Rig only: `1` fills the fantasy draft object's old table room (+324..+14848) when it is made and logs whether anything wrote it when it is destroyed (`tools/e2e/fantasy_draft_check.ps1`), and logs each team block's skater / goalie counts at the league set-up | `offline/franchise/fantasy_draft_check.cpp` |
| `NHL_GMC_EMPTY_PAGE_ORG` | `0` turns off the organisation put into a GM Connected players page before it is read (an empty page marked a garbage organisation loaded) | `online/client/gm-connected/gmc_trace.cpp` |
| `NHL_MENU_KBM_LOG` | `1` logs keyboard and menu mouse changes, including player one’s buttons, sticks and triggers when gameplay keys change (`tools/e2e/menu_kbm_test.ps1`) | `shared/input/menu_kbm.cpp` |
| `NHL_TEAM_SOURCE_GUARD` | `0` turns off the team-for-side native's and setter's null team-source guards (sub_82AB7010, sub_82AB7250) | `online/client/gm-connected/team_source_guards.cpp` |
| `NHL_TEST_NULL_TEAM_SOURCE` | Rig only: the n-th sub_82AB7010 call sees no team source | `online/client/gm-connected/team_source_guards.cpp` |
| `NHL_TEST_NULL_TEAM_SETTER` | Rig only: the n-th sub_82AB7250 (team-for-side setter) call sees no team source | `online/client/gm-connected/team_source_guards.cpp` |
| `NHL_FACEOFF_SCALE` | `0` turns off setting on-ice skaters' height scale from their height before online faceoff placement | `online/client/spectating/c1_capture.cpp` |
| `NHL_TEST_FACEOFF_SCALE` | Rig only: `<scale>[@<NHL_PROFILE_NAME>]`, that copy sets team 0's first on-ice skater's scale before the first placement | `online/client/spectating/c1_capture.cpp` |
| `NHL_TEST_FACEOFF_HEIGHT` | Rig only: `<object>:<scale>[@<NHL_PROFILE_NAME>]`, that copy takes that object's height as giving that placement scale (copies disagreeing on a human's height) | `online/client/spectating/c1_capture.cpp` |
| `NHL_ROSTER_FAST_SCAN` | `0` uses the original per-row comparisons for unindexed offline 32-team database searches. Also disabled when NHL_ONLINE is present. | `shared/performance/roster_query.h` |
| `NHL_LIST_GUARD` | `0` turns off the checked list walk (sub_827992A8) | `offline/franchise/list_guard.cpp` |
| `NHL_TEST_BAD_LIST_LINK` | Rig only: the n-th list walk from the container iterator (return 0x8279F0B8) sees a link of 01000000 | `offline/franchise/list_guard.cpp` |
| `NHL_PLAYER_TYPE_GUARD` | `0` turns off the player-type range check (sub_829D2918) | `offline/rosters/player_type_guard.cpp` |
| `NHL_TEST_PLAYER_TYPE` | Rig only: every player type the league screens show reads `<n>` (with the guard off too) | `offline/rosters/player_type_guard.cpp` |
| `NHL_CPU_FILL_SEED` | `0` turns off the per-place seeding of the EASHL CPU fill (each CPU player's generator draws then follow every earlier place's, as in the original game) | `online/client/lobby/lobby_positions.cpp` |
| `NHL_TEST_CPU_FILL_SKEW` | Rig only: the copy in this player slot draws the gameplay generator once more just before the EASHL CPU fill (a moved stream, as on the split copies of prod games 8541/8542) | `online/client/lobby/lobby_positions.cpp` |
| `NHL_TEST_GOALIE_LOOKUP` | Rig only: every EASHL CreatedPlayer G lookup answers this roster index first (`0` reproduces "picked G, played a skater") | `online/client/lobby/lobby_positions.cpp` |
| `NHL_TEST_WHISTLE_MINOR` | Rig only, `1` with `NHL_TEST_WHISTLE`: three seconds before each whistle a minor on a skater of the team without the puck, another skater each time, so players join into real penalties. | `shared/diagnostics/test_events.cpp` |
| `NHL_TEST_FACEOFF_PAUSE` | Rig only, `<n>`: the match stands still for about 25 s at its n-th faceoff, between the faceoff and the restore, as when a player pauses right there; `churn.ps1` step `paused <n>`. | `shared/diagnostics/test_events.cpp` |
| `NHL_TEST_GOALS` | Rig only: `<seconds left>:home;<seconds left>:away`: a shot into the net in each of the three seconds from there, by the period clock, so copies that joined during the match make the same goal (`NHL_TEST_EVENTS` runs on the starters' copies only: anything it does after a join puts the joiners out of step). | `shared/diagnostics/test_events.cpp` |
| `NHL_TEST_EVENTS` | Rig only, offline and online (every copy alike: sim state): `<tick>:<op>;...` (`,` or `;`), ticks = live-play A ticks since the match began. `penalty-shot:home` / `penalty-shot:away`: that team's centre gets a penalty shot; `next-period`: this period's clock drops to 1 s; `goal:home` / `goal:away`: a shot put 0.25 m in front of the other goal line at 20 m/s, so the game's own goal code counts it (one shot every 20 ticks, at most 10; logs `[test-events] ... goal by home counted`). `goal:user`: the same once a skater someone plays has the puck, so he is the scorer. `minor` calls delay of game on a skater from the team without the puck. `minor:tripping`, `minor:hooking`, `minor:holding`, `minor:holding-alt`, `minor:holding-stick` and `minor:high-sticking` select the named infraction. Append `:home` or `:away` to a minor to choose the offending side. `minor:center`: on its centre, a human on the rigs. `penalty-whistle` ends live play if a delayed penalty is pending. Use `NHL_TEST_EVENTS=102:minor;230:penalty-whistle` for a quick penalty cut. `reentry` sends a loose puck back across the home attacking blue line. Possession and offside rules still apply. `end`: the period clock (game state `0x83C87508` +426, seconds left) to 1 s, and every later period 1 s: the match ends within seconds (score first, or a tie goes to OT/shootout). `log`: puck and goalie positions. Example `NHL_TEST_EVENTS=120:goal:home;240:end` | `shared/diagnostics/test_events.cpp` |
| `NHL_TEST_EMPTY_NETS` | Rig only, offline: `1` requests both goalie pulls (blocked in Arcade Threes) 60 A ticks into every stretch of live play (the game's own pull, `sub_833DCFD8`), so CPUs score fast (`scorer_banner_test.ps1 -EmptyNets`) | `shared/gameplay/overtime.cpp` |
| `NHL_FIGHT_TRACE` | `1`: fight-rules trace | `online/client/match/fight_rules.cpp` |
| `NHL_WAITING_PLAYERS` | `0`: never show the "waiting to skip / resume" gamertag strip | `online/client/match/waiting_players.cpp` |
| `NHL_STORY_STRAGGLER` | `<records>`: how long the story barrier waits for copies still in their presentation once one is done (default 90 = 3 s; `0` waits for all). Same value on every copy | `online/client/netplay/story_barrier.cpp` |
| `NHL_DET_STORYPIN` | rigs, offline: STORYTELLER and PRE_FACEOFF end that many A ticks after their first readiness call, not when the scripts end (`determinism_check.ps1` sets 120) | `online/client/netplay/story_barrier.cpp` |
| `NHL_STORY_BARRIER` | `0` off, `1` forces on the STORYTELLER / PRE_FACEOFF flag-word barrier; default on in online team games | `online/client/netplay/story_barrier.cpp` |
| `NHL_TEST_P<N>_ENV` | Rig only (`tools\e2e\online_local.ps1`): `K=V,K2=V2` extra environment for copy N only | `tools/e2e/online_local.ps1` |
| `NHL_GMC32` | `1`/`0` forces the 32-team GM Connected mode (30 or 32 NHL teams, 60 or 64 league teams follow it) | `online/client/gm-connected/gmc32.cpp` |
| `NHL_GMC32_PROBE` | Any non-0: log first call of probed functions and notes | `online/client/gm-connected/gmc32.cpp` |
| `NHL_GMC_FAST` | Default on. Set to `0` before launch to restore individual season schedule uploads, original serialization, blocking waits, reply lookup and player weight loop. Both settings log advance timings. | `online/client/gm-connected/gmc_perf.h`, `gmc_fixes.cpp` |
| `NHL_GMC_TRACE` | Any non-0: GM Connected trace with guest call chains | `online/client/gm-connected/gmc_trace.cpp` |
| `NHL_IMPORT_TRACE` | Any: import tracer, only in builds with `NHLLEGACY_IMPORT_TRACE=ON` (`import_trace.gen.cpp`) | `shared/diagnostics/import_trace.h` |
| `NHL_IMPORT_TRACE_FIRST` | Number of first calls logged per import (default 4) | `shared/diagnostics/import_trace.h` |
| `NHL_IMPORT_TRACE_ONLY` | `<name>,<name>,...`: log only these imports (e.g. `NtCreateFile,NtReadFile,XamContentClose`) | `shared/diagnostics/import_trace.h` |
| `NHL_ROSTER_UPGRADE_DUMP` | `<folder>`: the boot roster upgrade writes `current.db`, `<save>.old.db`, `<save>.upgraded.db`, and each Load Roster `loaded.db` (tools/content/verify_roster_upgrade.py reads them) | `offline/rosters/save_migration.cpp` |
| `NHL_SESSION_TRACE` | `1`: log Team Play's session view rows and the settings adaptor | `online/client/lobby/session_settings.cpp` |
| `NHL_SESSION_SETTINGS` | `0` turns off the session-settings changes (Ejections row, Club Rules default) | `online/client/lobby/session_settings.cpp` |
| `NHL_TEST_WHISTLE` | Rig only: `<n>` blows the whistle in live play each time the clock reaches a multiple of n seconds, the same tick on every copy (`otp_match.ps1 -Churn` sets 45), so joiners get a faceoff soon | `shared/diagnostics/test_events.cpp` |
| `NHL_TEST_SLOTS`, `NHL_DEDICATED_TEST_SLOTS` | Rig only, set both (the games', the relay's): a match has this many player slots instead of 12, so a few joins reach the reuse of a leaver's slot | `online/client/spectating/midjoin.cpp`, `online/rust/crates/relay/src/dedicated/promotion.rs` |
| `NHL_TEST_SLOW_PC` | `<seconds>` (rigs): a copy that joins a match stays ten seconds behind, and gives up after this long instead of four minutes | `online/client/spectating/observer_feed.cpp` |
| `NHL_TEST_FULL_POOL` | `<bytes>` (rigs): every request of that size or more in the RENDER memory pool finds no room and is borrowed from another pool | `shared/runtime/heap_overflow.cpp` |
| `NHL_TEST_CONTACTS` | `<n>` (rigs, every copy): the collision engine's contact stack is full at n records instead of 256 | `shared/runtime/contact_stack_guard.cpp` |
| `NHL_TEST_SKATERS` | `3` (rigs): a session this copy creates is 3 on 3 | `online/client/lobby/session_settings.cpp` |

## Audio and voice

| Env var | Effect | File |
|---|---|---|
| `NHL_WOMENS_COMMENTARY_TRACE` | Log [English commentary](pwhl.md#english-commentary-for-women) event IDs, subject slots, heads and replacement offsets | `shared/media/womens_commentary.cpp` |
| `NHL_AUDIO_JOBS`, `NHL_AUDIO_PROF`, `NHL_AUDIO_GAIN`, `NHL_AUDIO_ZIPPER`, `NHL_AUDIO_ARGS`, `NHL_AUDIO_GAINLOG`, `NHL_AUDIO_GAINLOG_DELAY`, `NHL_AUDIO_CUBIC`, `NHL_AUDIO_SEGFIX`, `NHL_AUDIO_SRCCHECK`, `NHL_MIX_DUMP`, `NHL_MIX_STAMPS`, `NHL_FP_PROBE`, `NHL_STAGE_PROBE`, `NHL_COPY_CHECK`, `NHL_HISTORY_CHECK`, `NHL_PITCH_PROBE`, `NHL_CONVERT_CHECK`, `NHL_CHAIN_PROBE`, `NHL_VOICE_DUMP_ONLY`, `NHL_VOICE_DUMP_DELAY`, `NHL_VOICE_DUMP_SECS` | Mixer / voice-engine probes, each documented in the table of the audio_probe section of [probes-and-diagnostics.md](probes-and-diagnostics.md) | `shared/diagnostics/audio_probe.cpp` |
| `NHL_VOICE_DUMP` | In `shared/diagnostics/audio_probe.cpp`: `<dir>` for per-voice stage WAVs. In `online/client/social/voice.cpp`: file for a WAV of what the voice-chat player plays (16-bit 48 kHz mono) | `shared/diagnostics/audio_probe.cpp`, `online/client/social/voice.cpp` |
| `NHL_VOICE` | `0` turns voice chat off | `online/client/social/voice.cpp` |
| `NHL_VOICE_TONE` | `<hz>`: send a sine tone instead of the microphone | `online/client/social/voice.cpp` |
| `NHL_VOICE_STATS` | `1`: log packet counts every 10 s | `online/client/social/voice.cpp` |
| `NHL_VOICE_SILENT` | `1`: play nothing | `online/client/social/voice.cpp` |
| `NHL_VOICE_LOOPBACK` | `1`: offline, what is sent comes back from "Echo" | `online/client/social/voice.cpp` |
| `NHL_VOICE_MIC_MUTED` | `1` or a profile name: start with the microphone muted (all copies or only that profile) | `online/client/social/voice.cpp` |

## Front-end, assets, VP6 and misc diagnostics

| Env var | Effect | File |
|---|---|---|
| `NHL_APT_TRACE` | `1`: log front-end ActionScript `trace()` lines as `[apt]` | `shared/frontend/apt_trace.cpp` |
| `NHL_VP6_BRIDGE` | Default on; `0` opts out of the host ffmpeg VP6 decode bridge (ffmpeg inherits only its stdout pipe and stderr; a movie whose ffmpeg run ends without a frame is not retried) | `shared/media/vp6_hooks.cpp`, `shared/media/vp6_bridge.cpp` |
| `NHL_VP6_FFMPEG` | Path of `ffmpeg.exe` for the bridge (default `ffmpeg.exe` on PATH) | `shared/media/vp6_bridge.cpp` |
| `NHL_VP6_LAST_OPEN_HOST` | Set internally (`SetEnvironmentVariableA`) to the host path of the last `.vp6` the guest opened | `shared/filesystem/loose_tree_device.cpp`, `shared/media/vp6_bridge.cpp` |
| `NHL_VP6_LAST_OPEN` | Set internally: guest path of the last opened movie; consumed by the movie-setup hook (`sub_8277ABB8`) | `shared/media/vp6_bridge.cpp`, `shared/media/vp6_bridge.h` |
| `NHL_VP6_IDCT`, `NHL_VP6_RECON`, `NHL_VP6_PUB`, `NHL_VP6_PUB2`, `NHL_VP6_TESTPAT`, `NHL_VP6_CHUNK`, `NHL_VP6_RGBA`, `NHL_VP6_TRAP` | VP6 codec RE taps (hex address values for `RGBA` and `TRAP`); see the diag_hooks section of [probes-and-diagnostics.md](probes-and-diagnostics.md). `NHL_VP6_TAP` is only mentioned in a comment as an SDK-side log, not read in `offline/`, `online/client/` and `shared/` | `shared/media/vp6_hooks.cpp` |
| `NHL_LOG_ASSET_OPENS` | Any: log every loose asset the guest opens (`[asset-open] path (bytes)`) | `shared/filesystem/loose_tree_device.cpp` |
| `NHL_TRACE_STICK_OPEN` | Any: capture host stack at `stickN.big` opens to `stick_caller_trace.txt` | `shared/filesystem/loose_tree_device.cpp`, `shared/diagnostics/stick_caller_trace.h` |
| `NHL_TRACE_TEXLIB_OPEN` | Any: capture host stack at `texlib_N.rx2` opens to `texlib_caller_trace.txt` | `shared/filesystem/loose_tree_device.cpp` |
| `NHL_INJECT_CAPTURE` | Any: hash served `.rx2` payloads into the injection registry for texture-base correlation | `shared/filesystem/loose_tree_device.cpp` |
| `NHL_LOOSE_PROBE` | Any: log each distinct union-device probe | `shared/filesystem/union_device.cpp` |
| `NHL_MENU_PROBE` | `1` or `<file>`: menu latency probe | `shared/diagnostics/menu_probe.cpp` |
| `NHL_CRASH_REPORT` | `0` disables the crash-report handler | `shared/diagnostics/crash_report.cpp` |
| `NHL_CRASH_TEST` | `<seconds>`: fault inside generated code after that long (rig check) | `shared/diagnostics/crash_report.cpp` |
| `NHL_CRASH_TEST_GPU` | `<seconds>`: abort on a thread named "GPU Submission" after that long (device-lost report and dialog check) | `shared/diagnostics/crash_report.cpp` |
| `NHL_CRASH_NO_DIALOG` | Any: no message box after a graphics-device-lost crash report | `shared/diagnostics/crash_report.cpp` |
| `NHL_HANG_WATCHDOG` | `0` turns off the freeze report (`logs/crash_<UTC>_hang.txt` after no game frame for `NHL_HANG_SECONDS`) | `shared/diagnostics/hang_watchdog.cpp` |
| `NHL_HANG_SECONDS` | Seconds without a new game frame before a freeze report (default 10, at least 3) | `shared/diagnostics/hang_watchdog.cpp` |
| `NHL_HANG_TEST` | `<seconds>`: the render thread sleeps 20 s that long into play (freeze report rig, `tools/e2e/hang_report_test.ps1`) | `shared/diagnostics/hang_watchdog.cpp` |
| `NHL_CRASH_STACK` | `1`: log new access-violation call chains to `crash_stack.txt` | `shared/diagnostics/dev_watch.cpp` |
| `NHL_WATCH`, `NHL_WATCH_TEXT`, `NHL_WATCH_TEXT_AFTER`, `NHL_WATCH_TEXT_AT`, `NHL_WATCH_TEXT_UPPER_AT`, `NHL_WATCH_TEXT_EVERY_MS`, `NHL_WATCH_TEXT_NEW`, `NHL_WATCH_READS_LATER`, `NHL_SAMPLE` | Hardware watchpoints and call-chain sampler; syntax in the dev_watch section of [probes-and-diagnostics.md](probes-and-diagnostics.md) | `shared/diagnostics/dev_watch.cpp` |
| `NHL_THREAD_PROBE` | `1`: guest thread pacing probe | `shared/diagnostics/thread_probe.cpp` |
| `NHL_SCORE_PROBE` | `1` chain logger, `2` plus scan | `online/client/diagnostics/score_probe.cpp` |
| `NHL_CAM_PROBE` | `1`: camera probe logging | `shared/diagnostics/camera_probe.cpp`, `shared/gameplay/camera_director_lock.cpp` |
| `NHL_CAM_FORCE` | `0`/`1`: force the director orientation getter (experiment; ignored when `NHL_ONLINE` is set and not `0`) | `shared/diagnostics/camera_probe.cpp` |
| `NHL_LOG_LEVEL` | `debug` / `trace` etc.: applies the SDK log level to all categories | `app.h` |
| `NHL_BETA_D3D12_DEBUG` | Any: enable the D3D12 debug layer (set before the device is created); messages go to the log | `app.h`, `cp.cpp` |
| `NHL_BACKEND` | `beta`: legacy D3D12 "beta" owned-draw backend (forces bindful descriptors, synchronous PSO creation, no tiled shared memory) | `app.h`, `cp.cpp`, `shared/renderer/core/nhl_command_processor.h` |
| `NHL_BETA_PSO_SYNC` | Number of D3D12 pipeline creation threads under beta (default 0 = synchronous) | `app.h` |
| `NHL_BETA_TILED` | Any: keep D3D12 tiled shared memory under beta (default off) | `app.h` |
| `NHL_DUMP_TUNABLES`, `NHL_DUMP_TUNABLES_RUNTIME`, `NHL_DUMP_OVERALL_WEIGHTS`, `NHL_DUMP_OVERALL_RUNTIME`, `NHL_DUMP_IMAGE`, `NHL_ANIM_DECODE`, `NHL_DUMP_DELAY_MS` | Startup dump modes and the wait (ms) for runtime ones; table in the tunable_registry_dump section of [probes-and-diagnostics.md](probes-and-diagnostics.md) | `app.h` (the `NHL_ANIM_DECODE` harness itself is `shared/media/anim_decode.cpp`) |
| `NHL_REPLAY_XTR` | `<frame.xtr>`: replay a captured frame through the live backend instead of launching the guest, writes `replay_frame.png`, then exits | `app.h`, `cp.cpp`, `vk_backend.cpp` |
| `NHL_REPLAY_BENCH` | `<iterations>`: with `NHL_REPLAY_XTR`, benchmark the SDK command processor on the replayed frame | `app.h`, `vk_backend.cpp` |

## Renderer: capture, replay and the D3D12 beta path

All in `shared/renderer/core/nhl_command_processor.cpp` unless noted. These belong to the D3D12 "beta" owned-draw/takeover
path (`NHL_BACKEND=beta`, and the `NHL_HIGHCUT_*` plume experiments) and are diagnostics from the renderer investigation
(history: `documentation/archive/agent-coordination-handoff.md`, `documentation/archive/tier1-backend-build-order.md`, `docs/highcut-*.md`). The shipping
path is Vulkan (`NHL_VK_*`).

### Capture and ground-truth dumps

| Env var | Effect |
|---|---|
| `NHL_CAPTURE_FRAME` | `<n>`: one-shot trace of frame n to `gpu_trace/` |
| `NHL_CAPTURE_STREAM` | `<start>:<end>`: streaming trace bracketing those frames |
| `NHL_CAPTURE_FULL` | `1`: at the start of a streaming capture force re-record of all guest RAM |
| `NHL_DRAW_INVENTORY` | `1`: per-draw frame-feature inventory |
| `NHL_SHOT_FRAME` | `<n>`: grab the presented frame via the presenter (`live_frame.png`) for comparison with offline replay |
| `NHL_SHOT_CONTINUOUS` | Overwrite `live_frame.png` every frame |
| `NHL_SHOT` | Named in a comment about the capture path (see `NHL_SHOT_FRAME`) |
| `NHL_DUMP_ADDRS` | `"0x1AF09000,..."`: dump each guest address as a 1280x720 8888 image |
| `NHL_DUMP_FRAME` | Frame at which `NHL_DUMP_ADDRS` dumps (default 30) |
| `NHL_DUMP_TILED` | Untile the Xenos 32bpp tiled layout for those dumps |
| `NHL_BETA_CAPTURE_FRAME` | `<n>`: capture frame n instead of frame 0 (streaming traces) |
| `NHL_BETA_GPUDUMP` | `"0xADDR,..."`: copy those guest addresses out of beta's shared-memory GPU buffer at end of frame |
| `NHL_BETA_GPUDUMP_W`, `NHL_BETA_GPUDUMP_H`, `NHL_BETA_GPUDUMP_LINEAR`, `NHL_BETA_GPUDUMP_ALPHA` | Dump dimensions, linear (skip untile) layout, include alpha |
| `NHL_BETA_EDRAMDUMP` | `"base:pitch:W:H,..."`: read beta's live EDRAM buffer |
| `NHL_BETA_EDRAMDUMP_ALPHA` | Include alpha in EDRAM dumps |
| `NHL_BETA_FLAT_DUMP` | Write each per-resolve host-texture snapshot (flat path) |
| `NHL_BETA_WATCH_ADDR` | `0x...`: log every trace memory write covering that guest address |
| `NHL_BETA_RENDERDOC` | Programmatic RenderDoc capture bracketing the takeover |
| `NHL_BETA_RDOC_ORACLE` | Bracket the base-path draws for inspection in RenderDoc |
| `NHL_HIGHCUT_FRAME_CAPTURE` | High-cut C-5a dense per-frame index of owned draws |
| `NHL_HIGHCUT_CAPTURE_ANYFRAME` | Opt out of the C-5i broadcast-frame guard (keep any frame) |
| `NHL_HIGHCUT_CAPTURE_MIN3D` | Threshold of dense full-res 3D draws that latches a frame (default 150) |
| `NHL_INJECT_CORRELATE` | Stage-1 auto-mapping of guest texture bases to loose assets during a capture/replay frame |
| `NHL_INJECT_REGISTRY_ROOT` | Root scanned to populate the injection registry on replay (default `_compiled`) |
| `NHL_INJECT_REGISTRY_CATEGORIES` | Categories filter for that scan |

### D3D12 beta path: setup, render targets, depth, EDRAM

| Env var | Effect |
|---|---|
| `NHL_BETA_RT_PATH` | `rov` or (default) `rtv` render-target cache path |
| `NHL_BETA_SSAA` | Internal-resolution supersampling factor (1-4) |
| `NHL_BETA_MSAA` | `1|2|4`: true MSAA (forces SSAA off) |
| `NHL_BETA_TAKEOVER` | Full-frame takeover: draws render into beta's offscreen RT instead of delegating |
| `NHL_BETA_LIVE` | Present beta's offscreen RT to the window every frame |
| `NHL_BETA_LIVE_START_FRAME` | `<n>`: arm the live takeover at frame n (default 0 = immediate) |
| `NHL_BETA_LIVE_HOTKEY` | F10 arms the live takeover |
| `NHL_BETA_LIVE_TRACE` | Trace live-path events |
| `NHL_BETA_LIVE_NO_INVALIDATE` | Disable live invalidation (probe) |
| `NHL_BETA_MAX_DRAW` | Cap on takeover draws |
| `NHL_BETA_NO_PRESENT` | Skip the live present (isolate its direct-queue submission) |
| `NHL_BETA_DEPTH` | Bring up a depth target lazily on the first owned draw |
| `NHL_BETA_DEPTH_CLEAR` | Far depth clear value (1.0 default; 0 for reversed-Z) |
| `NHL_BETA_DEPTH_DIAG` | Read back depth min/max/spread |
| `NHL_BETA_DEPTH_FORCE_NEVER` / `NHL_BETA_DEPTH_FORCE_ALWAYS` | Diagnostic: force depth compare NEVER / ALWAYS |
| `NHL_BETA_EDRAM` | Route owned draws through the EDRAM multi-pass path |
| `NHL_BETA_EDRAM_DIAG` | Log color/depth base+pitch of each draw |
| `NHL_BETA_NO_RESEED` | Skip the per-frame EDRAM snapshot reseed |
| `NHL_BETA_ZFAR`, `NHL_BETA_ZFAR_BASE`, `NHL_BETA_ZFAR_COUNT` | Far-seed the player's depth EDRAM tiles in the cached snapshot |
| `NHL_BETA_RESOLVE_DIAG` | Log per-resolve registers (also read with `NHL_BETA_DEPTH_DIAG`) |
| `NHL_BETA_SKIP_RESOLVE` | `3,4,5`: skip those SDK resolves |
| `NHL_BETA_FORCE_SAMPLE` | `<n>`: override `copy_sample_select` |
| `NHL_BETA_WINOFF` | Prototype fold-aware predicated-tiling window offset |
| `NHL_BETA_VP_FULLRT` | Use the full render target for the viewport |
| `NHL_BETA_ROV_ZERO_SIGNS` | Zero texture signs on ROV (control; do not set: it makes the player disappear) |
| `NHL_BETA_CLEAR_DIAG` | Clear with purple instead of black |
| `NHL_BETA_FLAT` | High-cut multi-pass flat path (route a) |
| `NHL_BETA_FLAT_DIAG`, `NHL_BETA_FLAT_KEEPFIRST`, `NHL_BETA_FLAT_DEPTH_COPY`, `NHL_BETA_FLAT_CLEAR`, `NHL_BETA_FLAT_FAKE` | Flat-path diagnostics and behaviour toggles (see comments in `cp.cpp` near each) |
| `NHL_BETA_NO_UNFOLD` | Disable the flat-path viewport un-fold |

### D3D12 beta path: draws, textures, shaders

| Env var | Effect |
|---|---|
| `NHL_BETA_NODRAW` | Do not issue the owned draw |
| `NHL_BETA_SKIP_DRAW` / `NHL_BETA_ONLY_DRAW` | Comma lists of draw indexes to skip / render only |
| `NHL_BETA_SKIP_RANGE` | `lo-hi`: skip geometry of draws in that index range |
| `NHL_BETA_TEXONLY` | Skip geometry of untextured draws |
| `NHL_BETA_ZEN_FILTER` | `1` render only depth-tested draws, `0` only non-depth-tested |
| `NHL_BETA_NOBLEND`, `NHL_BETA_NOCULL`, `NHL_BETA_NOALPHA` | Force blend / cull / alpha test off |
| `NHL_BETA_NOTEX`, `NHL_BETA_NOSAMP`, `NHL_BETA_NOSHMEM` | Opt out of texture binding / own samplers / the shared-memory heap path |
| `NHL_BETA_SAMP` | Gate for reading the CP's private bindful heap pointer (sampler heap diag) |
| `NHL_BETA_FAKETEX` | Bind a solid red texture in place of the real one |
| `NHL_BETA_NO_VSTEX_CPU` | Disable the CPU-built vertex-shader texture upload path |
| `NHL_BETA_PSTEX_DIAG`, `NHL_BETA_PS_TRANSP_RANGE`, `NHL_BETA_MISSING_TRANSP`, `NHL_BETA_PS_SHOW` | Pixel-shader texture diagnostics: log bindings, bind NULL SRV for a range, opt-in missing-texture transparency, show missing as red |
| `NHL_BETA_PS_BANK_OLD` | A/B back to the old shared-bank read |
| `NHL_BETA_BIND_DIAG`, `NHL_BETA_INJECT_DIAG` | Binding / injection diagnostics (shared-memory upload probe) |
| `NHL_BETA_UCODE_DRAW` | `<rendered idx>`: dump VS/PS ucode disassembly of that textured draw |
| `NHL_BETA_VTX_DUMP` | `<draw_index>`: ground-truth decode of that draw's vertices |
| `NHL_BETA_VTX_DIAG`, `NHL_BETA_NO_VTX_INVALIDATE`, `NHL_BETA_VTX_INV_MAX_MB` | Vertex range invalidation diagnostics and cap |
| `NHL_BETA_SHMEM_MB`, `NHL_BETA_SCAN_MB`, `NHL_BETA_TEX_WIN_MB` | Shared-memory residency size (default 512 MB), scan range (default 512 MB), texture window |
| `NHL_BETA_PROBE_ADDR` | `0x...`: probe a specific guest address instead of scanning |
| `NHL_BETA_PROBE_INVALIDATE` | Force the invalidation (control) |
| `NHL_BETA_INJECT` | `<addr>=<relpath.rx2>[:slot];...`: loose-asset texture injection (replay only) |
| `NHL_BETA_INJECT_ROOT`, `NHL_BETA_INJECT_SIDECAR`, `NHL_BETA_INJECT_ALLOW_LINEAR`, `NHL_BETA_INJECT_SWAP16` | Injection root (defaults to `game/_compiled` under the working directory), sidecar json (or auto `<xtr>.inject.json`), allow LINEAR slots, 16-bit-pair swap |

### High-cut / plume path (renderer side)

| Env var | Effect |
|---|---|
| `NHL_HIGHCUT_LIVE_FEED` | Feed the plume side live each frame instead of disk replay |
| `NHL_HIGHCUT_MT_PRODUCER` | Multi-threaded per-draw packet producer (`documentation/archive/mt-producer-stage1-plan.md`) |
| `NHL_HIGHCUT_MT_SYNC`, `NHL_HIGHCUT_MT_LIVEREAD` | Debug ladder: consumer on the CP thread / read live instead of the snapshot |
| `NHL_HIGHCUT_DRAWCACHE`, `NHL_HIGHCUT_DRAWCACHE_HASHLEN` | F-5 draw-level cache (needs live feed); hash prefix length (0 = full content) |
| `NHL_HIGHCUT_GEOM_BYID` | Geometry by id (needs live feed) |
| `NHL_HIGHCUT_KEEP_OWNED_DRAW` | `1`: keep the SDK owned render after the packet is built (default skips it under live feed) |
| `NHL_HIGHCUT_NO_READBACK_RESOLVE` | Opt out of the default `readback_resolve=full` |
| `NHL_HIGHCUT_NO_YFLIP`, `NHL_HIGHCUT_NOCULL` | Disable Y flip / force no culling |
| `NHL_HIGHCUT_PRESENT` | Hand translated SPIR-V to the plume Vulkan thread (`shared/gpu/hooks/plume_present.cpp`) |
| `NHL_HIGHCUT_SPIRV_PROBE` | P-1: prove glslang builds/links |
| `NHL_HIGHCUT_XLAT_TEST`, `NHL_HIGHCUT_XLAT_DRAW` | P-3 shader translation test; which draw the plume bridge gets |
| `NHL_HIGHCUT_C5_CUBE` | Populated cube texture from untiled faces (C-5) |
| `NHL_HIGHCUT_PROFILE`, `NHL_HIGHCUT_VERBOSE`, `NHL_HIGHCUT_F4PROBE`, `NHL_HIGHCUT_BUSYPROBE`, `NHL_HIGHCUT_SNAPPROBE` | Profiling and logging probes (producer cost buckets, CP sub-breakdown, busy-vs-wait CPU time, snapshot cost) |

### Other renderer-side variables

`NHL_DEV_OVERLAYS` (overlay Developer page), `NHL_PROFILE_NAME` (chat overlay, rating card), `NHL_RATING_CARD_TEST`, `NHL_PRESENT_AHEAD`,
`NHL_FRAME_CSV`, `NHL_HOTKEY_CAPTURE`, `NHL_VK_*` are listed in the sections above.

## Not environment variables

These `NHL_*` tokens appear in code but are macros, compile definitions or prefixes:

| Token | What it is |
|---|---|
| `NHL_AUDIO_PROBE_CALL`, `NHL_AUDIO_ARGS_HOOK`, `NHL_AUDIO_RAWLOG_HOOK`, `NHL_STAGE_HOOK` | Hook-generating macros in `shared/diagnostics/audio_probe.cpp` |
| `NHL_VP6_SWEEP_HOOK` | Hook-generating macro in `shared/media/vp6_hooks.cpp` |
| `NHL_SDK`, `NHL_TRACE_IMPORT`, `NHL_SOCKET_IMPORT` | Macros in `online/client/network/live_imports.h` and `online/client/network/live_imports.cpp` that wrap SDK imports with tracing |
| `NHL_HAVE_VULKAN_BACKEND` | Compile definition from CMake option `NHLLEGACY_VULKAN_BACKEND` |
| `NHL_CPU_PAUSE` | `_mm_pause()` wrapper macro in `shared/performance/frame_pacing.cpp` |
| `NHL_PGO_INSTRUMENT` | Compile definition for PGO-instrumented builds |
| `NHL_CHAT_FILTER_TEST` | Compile definition: `tools/tests/test_chat_filter.cpp` builds `online/client/social/chat_filter.cpp` without the SDK |
| `NHL_DUMP_` | Prefix in a comment in `shared/app/nhllegacy_app.h` |
