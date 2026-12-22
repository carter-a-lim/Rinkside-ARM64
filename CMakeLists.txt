# nhllegacy - ReXGlue Recompiled Project
#
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
# C is enabled for the plume shader-embed (.c blobs from plume_file_to_c); CXX is the project.
project(nhllegacy LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE)
    include(tools/build/macos/configure.cmake)
    return()
endif()

# HTTPS downloads (FetchContent: Opus): a CMake built with GnuTLS and no trust store
# (WinLibs/MinGW) fails every certificate check ("no trust anchors configured") and
# leaves an empty archive. Git for Windows ships Mozilla's CA bundle; use it unless
# the configure names one.
file(TO_CMAKE_PATH "$ENV{ProgramFiles}/Git/mingw64/etc/ssl/certs/ca-bundle.crt" _git_ca)
if(NOT CMAKE_TLS_CAINFO AND EXISTS "${_git_ca}")
  set(CMAKE_TLS_CAINFO "${_git_ca}")
endif()

# Leave header mtimes out of precompiled headers (ours and glslang's), so a PCH
# built in another checkout is byte-identical and ccache can reuse it and every
# object compiled against it (documentation/workflows/build-speed.md). Code is unaffected.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    list(APPEND CMAKE_CXX_COMPILE_OPTIONS_CREATE_PCH -Xclang -fno-pch-timestamp)
    list(APPEND CMAKE_CXX_COMPILE_OPTIONS_USE_PCH -Xclang -fno-pch-timestamp)
endif()

include(generated/rexglue.cmake)

# Sources
set(NHLLEGACY_SOURCES
    shared/frontend/favorite_team_probe.cpp
    shared/frontend/favorite_schedule.cpp
    offline/rosters/roster_upgrade.cpp
    offline/mods/mods.cpp
    shared/app/language.cpp
    shared/performance/perf_mode.cpp
    shared/diagnostics/cp_prof.cpp
    online/client/profile/account.cpp
    online/client/network/http_session.cpp
    online/client/profile/name_tags.cpp
    online/client/profile/name_tag_hooks.cpp
    online/client/lobby/lobby_pictures.cpp
    online/client/match/live_score.cpp
    online/client/social/discord_presence.cpp
    online/client/social/chat.cpp
    online/client/match/scorer_banner.cpp
    online/client/profile/level_card.cpp
    shared/diagnostics/test_events.cpp
    online/client/social/chat_filter.cpp
    online/client/social/chat_hooks.cpp
    online/client/match/vote_kick.cpp
    online/client/match/waiting_players.cpp
    online/client/match/forfeit.cpp
    shared/app/main.cpp
    shared/runtime/kernel_stubs.cpp
    shared/diagnostics/diag_hooks.cpp
    shared/media/vp6_hooks.cpp
    shared/frontend/apt_trace.cpp
    shared/frontend/service_guard.cpp
    online/client/match/component_guards.cpp
    offline/franchise/career_init_guard.cpp
    online/client/gm-connected/team_source_guards.cpp
    offline/franchise/list_guard.cpp
    offline/rosters/player_type_guard.cpp
    shared/runtime/guard_patches.cpp
    shared/runtime/guard_patched.gen.cpp
    shared/media/vp6_bridge.cpp
    # Game-side present_grade_* cvar definitions: the SDK-side color-grade pass
    # was never captured in the title patch, so a from-public-source runtime
    # doesn't define them. Remove when the pass is reimplemented SDK-side.
    shared/media/present_grade_compat.cpp
    # Intel hybrid (P/E-core) thread placement: pins the process default CPU set to
    # the Performance cores so the recomp's heavy threads don't land on E-cores.
    # Env-gated (NHL_PIN_PCORES, default ON); no-op on AMD / non-hybrid CPUs. Called
    # from NhllegacyApp::OnPreSetup before any threads spin up.
    shared/performance/cpu_affinity.cpp
    # High-cut engine (H-1): D3D9 logical resource graph — pass-through hooks that
    # build the EDRAM-free RT/texture/resolve graph. Env-gated (NHL_HIGHCUT); no
    # behavior change. Supersedes the M1 correlation tap (shared/gpu/hooks/d3d9_tap.cpp,
    # kept in-tree for reference) — both override the same symbols, so only one may
    # be compiled into the target at a time.
    shared/gpu/hooks/d3d9_resources.cpp
    # Animation capture: hooks the DctAnimationAsset decode chain (sub_82CA9B20 ->
    # sub_82CA9618 -> sub_82CA7BD0) to record decoded poses. Env-gated
    # (NHL_ANIM_CAPTURE); pass-through when unset. Overrides distinct symbols from
    # the D3D9 hooks above, so it composes with them. See docs cba-format.md §6.
    shared/gpu/hooks/anim_capture.cpp
    # Headless animation-decode harness: invokes the real recompiled DctAnimationAsset
    # decoder offline (the runtime-hook above is dead — never fires). Env-gated
    # (NHL_ANIM_DECODE); Milestone 0 validates the host->guest call mechanism on the
    # leaf decode fns. See docs cba-format.md §6.
    shared/media/anim_decode.cpp
    # High-cut engine (H-2): first plume-driven frame — an in-process plume D3D12
    # swapchain driven by the guest Present hook. Env-gated (NHL_HIGHCUT_PRESENT).
    shared/gpu/hooks/plume_present.cpp
    # High-cut path C (P-1): glslang link/compile probe for the SPIR-V translator port.
    shared/gpu/hooks/highcut_spirv_probe.cpp
    # High-cut path C (P-2): ported Xenia Xenos->SPIR-V translator (rex:: adaptation of the
    # source whose headers the SDK ships but whose .cc it does not). P-2a = the SpirvBuilder.
    shared/gpu/spirv/spirv_builder.cc
    # P-2b = the SpirvShaderTranslator. NOTE: the SDK's spirv_translator.h is a ReXGlue-enhanced
    # kVersion-12 API (features forward-ported from Xenia's DXBC translator); these bodies are
    # upstream Xenia 95a5c3e (kVersion-6), reconciled to compile/link against the SDK header.
    # kVersion-12-only features are not implemented here. See documentation/archive/highcut-c-plume-renderer-plan.md.
    shared/gpu/spirv/spirv_shader_translator.cc
    shared/gpu/spirv/spirv_shader_translator_alu.cc
    shared/gpu/spirv/spirv_shader_translator_fetch.cc
    shared/gpu/spirv/spirv_shader_translator_memexport.cc
    shared/gpu/spirv/spirv_shader_translator_rb.cc
    # P-3 = the SpirvShader (Shader subclass the translator emits into).
    shared/gpu/spirv/spirv_shader.cc
    # Const data tables the SDK declares (ucode.h / util/draw.h) but doesn't export.
    shared/gpu/spirv/spirv_translator_tables.cc
    # Loose-file overlay: union-mount _compiled over the cache: scratch dir,
    # with per-file .dds -> .rx2 texture synthesis in the lower tree.
    shared/filesystem/union_device.cpp
    shared/filesystem/loose_tree_device.cpp
    # Stage-1 texture-injection registry + sidecar (auto address->asset mapping).
    shared/renderer/core/injection_registry.cpp
    # Custom renderer backend (Sprint 1: log-and-delegate over the SDK front-end)
    shared/renderer/core/nhl_graphics_system.cpp
    shared/renderer/core/nhl_command_processor.cpp
    # Trace replay + image dump, shared with tools/replay. Enables the in-host
    # replay-and-screenshot mode (NHL_REPLAY_XTR=<frame.xtr>): replays a captured
    # frame through the live backend + presenter and writes replay_frame.png.
    tools/replay/src/xtr_player.cpp
    tools/replay/src/image_dump.cpp
)

if(WIN32)
    add_executable(nhllegacy WIN32 ${NHLLEGACY_SOURCES} shared/assets/windows/rinkside.rc)
    # Test copies run unseen with NHL_HEADLESS=1 (cloaked by DWM, no taskbar button, no focus).
    target_sources(nhllegacy PRIVATE shared/diagnostics/headless.cpp)
    target_link_libraries(nhllegacy PRIVATE dwmapi)
else()
    add_executable(nhllegacy ${NHLLEGACY_SOURCES})
endif()

rexglue_setup_target(nhllegacy)

# SPIKE (documentation/archive/vulkan-rov-backend-spike-prompt.md): the SDK's Vulkan ROV backend is
# a COMPILE-TIME option (REXGLUE_USE_VULKAN, OFF in the stock win-amd64 zips). When
# CMAKE_PREFIX_PATH points at an SDK built with it ON, enable this to compile the
# NHL_VK_BACKEND env gate (shared/app/nhllegacy_app.h) and link the Vulkan graphics system.
option(NHLLEGACY_VULKAN_BACKEND "Link the SDK's Vulkan ROV backend (needs an SDK built with REXGLUE_USE_VULKAN=ON)" OFF)
if(NHLLEGACY_VULKAN_BACKEND)
    target_compile_definitions(nhllegacy PRIVATE NHL_HAVE_VULKAN_BACKEND=1)
    # Compiled ONLY in the Vulkan build dir — links the SDK's Vulkan backend symbols
    # that the default (D3D12-only) SDK does not export.
    target_sources(nhllegacy PRIVATE shared/renderer/core/nhl_vk_backend.cpp)
    # In-game enhancements/settings overlay (Guide-button toggle + perf HUD +
    # supersampling). VK-gated: it reads the Vulkan fps tap and is only created
    # under NHL_VK_BACKEND. Uses the SDK ImGui drawer (rexui/imgui, already linked).
    target_sources(nhllegacy PRIVATE shared/renderer/core/nhl_overlay.cpp)
    # In-game text chat box (online/client/social/chat.h); same drawer and input gate.
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_chat_overlay.cpp)
    # Post-game rating summary card (rank icons, rating change, progress).
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_rating_card.cpp)
    # EASHL scorer card (online/client/match/scorer_banner.h): a card over the scorer when a player scores; its backgrounds.
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_scorer_banner.cpp online/client/ui/nhl_scorer_backgrounds.cpp
                                    online/client/ui/nhl_card_pictures.cpp
                                    online/client/ui/nhl_level_badge.cpp online/client/ui/nhl_level_card.cpp)
    # Players' pictures beside their gamertags on the menus (online/client/lobby/lobby_pictures.h).
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_lobby_pictures.cpp)
    # Guest controller-input block while the overlay is open (overrides the guest
    # XamInputGetState import). VK-build-only so the default D3D12 build's input
    # path is unchanged.
    target_sources(nhllegacy PRIVATE shared/input/input_block.cpp)
    # Advanced controller settings: stick curves, remap, rumble, extra pads (shared/input/pad_tuning.h).
    target_sources(nhllegacy PRIVATE shared/input/pad_tuning.cpp)
    # Keyboard and mouse in the menus (shared/input/menu_kbm.h).
    target_sources(nhllegacy PRIVATE shared/input/menu_kbm.cpp)
    # The Konami code in the menus: the secret card background (online/client/profile/konami.h).
    target_sources(nhllegacy PRIVATE online/client/profile/konami.cpp)
    # Scripted pad 0 + frame captures for unattended test runs (NHL_DEV_PAD).
    target_sources(nhllegacy PRIVATE shared/diagnostics/dev_pad.cpp)
    # Guest clock sped up from launch to the main menu (NHL_FAST_BOOT=<speed>), off by default.
    target_sources(nhllegacy PRIVATE shared/app/fast_boot.cpp)
    # One match per seed for CPU benchmarks (NHL_DEV_BENCHSEED, shared/diagnostics/dev_bench_seed.cpp).
    target_sources(nhllegacy PRIVATE shared/diagnostics/dev_bench_seed.cpp)
    # Lockstep netplay (NHL_NETPLAY=host | join:<ip>): per-frame UDP input exchange,
    # pads 0/1 = host/guest on both machines. Shares the VK-only XamInput seam above.
    target_sources(nhllegacy PRIVATE online/client/netplay/netplay.cpp online/client/netplay/netplay_hooks.cpp)
    # Referee determinism: guest ns stopwatch driven by the sim tick (NHL_DET_TICKCLOCK).
    target_sources(nhllegacy PRIVATE online/client/netplay/det_clock.cpp)
    # Deterministic, correctly rounded log2f for vlogefp (online/client/netplay/det_log2.h). Toggling it
    # recompiles every generated source.
    option(NHLLEGACY_DET_LOG2 "Route vlogefp's log2f to the deterministic online/client/netplay/det_log2.cpp" OFF)
    if(NHLLEGACY_DET_LOG2)
        target_sources(nhllegacy PRIVATE online/client/netplay/det_log2.cpp)
        target_compile_definitions(nhllegacy PRIVATE NHL_DET_LOG2=1)
        set_property(SOURCE ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES} APPEND PROPERTY
                     COMPILE_OPTIONS -include "${CMAKE_CURRENT_SOURCE_DIR}/online/client/netplay/det_log2.h")
    endif()
    # Guest thread pacing probe (NHL_THREAD_PROBE=1), pass-through otherwise.
    target_sources(nhllegacy PRIVATE shared/diagnostics/thread_probe.cpp)
    # Menu latency and pacing probe (NHL_MENU_PROBE=1), off by default.
    target_sources(nhllegacy PRIVATE shared/diagnostics/menu_probe.cpp)
    # Player 1 profile name/XUID from the launcher account (NHL_PROFILE_NAME).
    target_sources(nhllegacy PRIVATE shared/profile/profile.cpp)
    # Native online (NHL_ONLINE=1): Xbox Live emulation for the game's own EA
    # Blaze online mode, played peer to peer against a private Blaze server.
    target_sources(nhllegacy PRIVATE
        offline/pwhl/save_migration.cpp
        offline/rosters/save_migration.cpp
        online/client/gm-connected/league_transport.cpp
        online/client/hut/online_lineup.cpp
        online/client/hut/uniforms.cpp
        online/client/match/period_length.cpp
        online/client/match/roster_sync.cpp
        online/client/match/tuner_check.cpp
        online/client/network/datagrams.cpp
        online/client/network/live_imports.cpp
        online/client/network/online.cpp
        online/client/network/xnet.cpp
        online/client/profile/sign_in.cpp
        online/client/social/friends_invites.cpp
        online/client/ui/seasons_menu.cpp
        shared/rosters/guest_roster.cpp
        online/client/match/attention.cpp
    )
    # Direct path between two players' games, with the tunnel as fallback (online/client/network/direct_path.h).
    target_sources(nhllegacy PRIVATE online/client/network/direct_path.cpp)
    # In-game voice chat over the game tunnel (online/client/social/voice.h): WASAPI microphone and output,
    # Opus (fetched below, static).
    target_sources(nhllegacy PRIVATE online/client/social/voice.cpp online/client/social/voice_wasapi.cpp)
    include(FetchContent)
    set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    set(OPUS_DRED OFF CACHE BOOL "" FORCE)
    set(OPUS_OSCE OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(opus
        URL https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
        URL_HASH SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1)
    FetchContent_MakeAvailable(opus)
    target_link_libraries(nhllegacy PRIVATE opus ole32)
    # Online sync check: only a copy out of step with most players rewinds.
    target_sources(nhllegacy PRIVATE online/client/netplay/sync_vote.cpp)
    # Observer (NHL_OBSERVER=1): a slotless copy plays the relay's input stream, walks its own
    # menus and shows the match with a spectator camera.
    target_sources(nhllegacy PRIVATE online/client/spectating/observer.cpp online/client/spectating/observer_feed.cpp
      online/client/spectating/observer_walk.cpp online/client/spectating/observer_camera.cpp online/client/spectating/observer_session.cpp)
    # Observers of Versus/HUT matches and of full 12-player lobbies (online/client/spectating/observer_modes.h).
    target_sources(nhllegacy PRIVATE online/client/spectating/observer_versus.cpp online/client/spectating/observer_alias.cpp)
    # Faceoff checkpoints for a live mid-match spectator join (documentation/online/spectating-live-join.md).
    target_sources(nhllegacy PRIVATE online/client/spectating/c1_capture.cpp online/client/spectating/observer_join.cpp)
    # Spectating in the game's own menus: live games in the game browser, the scorebug tag,
    # the spectator pause menu (documentation/online/spectate-ui.md).
    target_sources(nhllegacy PRIVATE online/client/spectating/spectate_ui.cpp)
    # Versus/HUT on the relay: a late input repeats, nobody freezes (on by default; NHL_VERSUS_REPEAT=0 off).
    target_sources(nhllegacy PRIVATE online/client/netplay/versus_repeat.cpp)
    # Versus/HUT on the relay: the input send clock keeps to wall time (no stale burst, no 2x catch-up; NHL_VERSUS_PACE=0 off).
    target_sources(nhllegacy PRIVATE online/client/netplay/versus_pace.cpp online/client/netplay/versus_phase.cpp)
    # Online display lag (how far the picture trails the simulation).
    target_sources(nhllegacy PRIVATE online/client/netplay/display_lag.cpp)
    # Team Play sync snapshots uploaded to the match server, to find what makes a copy drift.
    target_sources(nhllegacy PRIVATE online/client/diagnostics/desync_trace.cpp)
    # The website's live 2D rink, from an observer copy (NHL_RINK_FEED; documentation/online/spectating-design.md).
    target_sources(nhllegacy PRIVATE online/client/spectating/rink_feed.cpp)
    # The website's Watch: this game joins the match the player picked there (contract C10).
    target_sources(nhllegacy PRIVATE online/client/spectating/spectate_remote.cpp)
    # The online player card (Team Play lobby header): the ranked EASHL line, PTS and GP.
    target_sources(nhllegacy PRIVATE online/client/profile/otp_card.cpp)
    # Phase 0B probe (NHL_PROBE=1): press latency, sim CPU per tick, fine digest, netstats.
    target_sources(nhllegacy PRIVATE online/client/diagnostics/probe.cpp online/client/diagnostics/probe_digest.cpp)
    # EASHL: a major penalty no longer brings a game misconduct (the player comes back).
    target_sources(nhllegacy PRIVATE online/client/match/match_rules.cpp)
    # EASHL: a fight only when both players press Y (no fights offered after big hits).
    target_sources(nhllegacy PRIVATE online/client/match/fight_rules.cpp)
    # Online team games: every copy leaves STORYTELLER and PRE_FACEOFF on the same record (flag-word barrier).
    target_sources(nhllegacy PRIVATE online/client/netplay/story_barrier.cpp)
    # Online: room for 600 received inputs per player, so a copy that falls behind keeps them.
    target_sources(nhllegacy PRIVATE online/client/netplay/input_queue_room.cpp)
    # Create Game Session (Team Play): OTP Club Rules on by default, an Ejections row.
    target_sources(nhllegacy PRIVATE online/client/lobby/session_settings.cpp)
    # EASHL 3 on 3: three skaters a side (documentation/online/eashl-3v3.md).
    target_sources(nhllegacy PRIVATE online/client/match/three_on_three.cpp)
    # GM Connected's ice logo (online/client/gm-connected/gmc_ice.cpp).
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc_ice.cpp)
    # The Zamboni.gg and RinkSide logos beside the center circle on every ice.
    target_sources(nhllegacy PRIVATE shared/frontend/ice_partners.cpp)
    # Lobby sessions: every human starts at the position they picked (lineup + lock).
    target_sources(nhllegacy PRIVATE online/client/lobby/lobby_positions.cpp)
    # Blaze's version refusal (draining slot, outdated game) gets its own popup text.
    target_sources(nhllegacy PRIVATE online/client/network/version_refusal.cpp)
    # GM Connected: NHL_GMC_TRACE=1 logs how the game reads each league service reply (dev); an empty players
    # page marks the organisation it asked for.
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc_trace.cpp)
    # GM Connected: a new league's first advance (online/client/gm-connected/gmc_fixes.cpp).
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc_fixes.cpp)
    # GM Connected League Members: a commissioner's actions on another member (online/client/gm-connected/gmc_members.cpp).
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc_members.cpp)
    # GM Connected Team Select when joining: a team's panel loads 500 ms after the last LT/RT, or on A.
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc_team_select.cpp)
    # GM Connected with 32 teams: the league code's changed functions (tools/codegen/gmc32_gen.py,
    # documentation/online/gmc-32-teams.md) and the switch they read.
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc32.cpp online/client/gm-connected/gmc32_patched.gen.cpp
        offline/franchise/fantasy_draft_check.cpp)
    # Offline leagues with 32 teams: a simulation guard (offline/franchise/bagm32.cpp, documentation/game/bagm-32-teams.md).
    target_sources(nhllegacy PRIVATE offline/franchise/bagm32.cpp)
    # HUT store: coin price only, no Microsoft Points option (online/client/hut/hut_store.cpp).
    target_sources(nhllegacy PRIVATE online/client/hut/hut_store.cpp)
    # HUT: the club's starting goalie starts, never the backup (online/client/hut/hut_goalie.cpp).
    target_sources(nhllegacy PRIVATE online/client/hut/hut_goalie.cpp)
    # HUT: training (and the head coach) boost the ratings in a game (online/client/hut/hut_boosts.cpp).
    target_sources(nhllegacy PRIVATE online/client/hut/hut_boosts.cpp)
    # HUT: a new club's logo and jerseys are the favourite team's (online/client/hut/hut_favorite.cpp).
    target_sources(nhllegacy PRIVATE online/client/hut/hut_favorite.cpp)
    # A dedicated game after a peer game: the peer game's tunnel is left out (online/client/network/tunnel_reuse.cpp).
    target_sources(nhllegacy PRIVATE online/client/network/tunnel_reuse.cpp)
    # Current NHL overtime: 3 on 3, a penalty gives the other team a skater.
    target_sources(nhllegacy PRIVATE shared/gameplay/overtime.cpp)
    # Goalie interference is penalized only if a goal follows, humans as CPU (tools/codegen/goalie_interference_gen.py).
    target_sources(nhllegacy PRIVATE shared/gameplay/goalie_interference.cpp shared/gameplay/goalie_interference.gen.cpp)
    # Hybrid icing compares the first playable puck tick for both teams.
    target_sources(nhllegacy PRIVATE shared/gameplay/hybrid_icing.cpp)
    set_source_files_properties(shared/gameplay/hybrid_icing.cpp PROPERTIES
        COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:Clang,GNU>:-ffp-contract=off>")
    # Team Play controller handoff when Club Rules are off.
    target_sources(nhllegacy PRIVATE online/client/match/team_play_lines.cpp)
    # PWHL expansion: the changed game functions (tools/codegen/pwhl_gen.py, documentation/game/pwhl.md); its
    # rules play offline only. overtime.cpp's penalty wrappers call two of them (pwhl_sub_*).
    # Saves from before it are converted at boot with the update's converter (offline/pwhl/save_convert.h).
    target_sources(nhllegacy PRIVATE offline/pwhl/pwhl.cpp offline/pwhl/pwhl_patched.gen.cpp offline/pwhl/save_convert.cpp
        offline/pwhl/rinksave/upgrade.cpp)
    # Online shootouts: the shootout camera follows the shooter, not into the crowd.
    target_sources(nhllegacy PRIVATE shared/gameplay/shootout_camera.cpp)
    # Dev aid: match camera orientation probe (NHL_CAM_PROBE=1).
    target_sources(nhllegacy PRIVATE shared/diagnostics/camera_probe.cpp)
    # Match cameras: sim and render threads take turns in the camera director (no mirrored camera).
    target_sources(nhllegacy PRIVATE shared/gameplay/camera_director_lock.cpp)
    # Helmets/gloves: equipment composites read their own resolve, not the last player's.
    target_sources(nhllegacy PRIVATE shared/media/composite_readback.cpp)
    # EASHL / Be A Pro: big attribute XP pool, Hockey Shop all unlocked.
    target_sources(nhllegacy PRIVATE shared/gameplay/pro_unlocks.cpp)
    # Dev aid: hardware write watchpoints on guest memory (NHL_WATCH).
    target_sources(nhllegacy PRIVATE shared/diagnostics/dev_watch.cpp)
    # Player crash reports: a fatal fault writes logs/crash_*.txt (the launcher uploads it).
    target_sources(nhllegacy PRIVATE shared/diagnostics/crash_report.cpp)
    # Player freeze reports: no new game frame for 10 s writes logs/crash_*_hang.txt (thread stacks).
    target_sources(nhllegacy PRIVATE shared/diagnostics/hang_watchdog.cpp)
    # Dev aid: robotic-audio investigation probes (NHL_AUDIO_* / NHL_MIX_DUMP, off unless set).
    target_sources(nhllegacy PRIVATE shared/diagnostics/audio_probe.cpp)
    target_link_libraries(nhllegacy PRIVATE dbghelp)
    # Dev aid: in-process CPU sampler, per-thread hot functions (NHL_CPU_SAMPLE).
    target_sources(nhllegacy PRIVATE shared/diagnostics/cpu_sampler.cpp)
    # Dev aid: log the first calls of every guest import (NHL_IMPORT_TRACE=1).
    # Regenerate with tools/codegen/gen_import_trace.py after adding an import override.
    option(NHLLEGACY_IMPORT_TRACE "Compile the guest import tracer" OFF)
    if(NHLLEGACY_IMPORT_TRACE)
        target_sources(nhllegacy PRIVATE shared/diagnostics/import_trace.gen.cpp)
    endif()
    # Score-location finder for result reporting (NHL_SCORE_PROBE=1).
    target_sources(nhllegacy PRIVATE online/client/diagnostics/score_probe.cpp)
    # Guest frame-rate cap (fps_cap setting / NHL_FPS_CAP), pass-through otherwise.
    target_sources(nhllegacy PRIVATE shared/performance/frame_pacing.cpp)
    # Allocator push/counter atomics without the global lock (NHL_FREELIST_LOCK=global = old).
    target_sources(nhllegacy PRIVATE shared/runtime/freelist_lock.cpp)
    # Pre-recorded shader/pipeline storage merged on boot (shader_seed.* by the exe).
    target_sources(nhllegacy PRIVATE shared/media/shader_seed.cpp)
    # Netcode determinism: sim jobs on the sim thread (NHL_DET_SYNCJOBS=1), pass timer
    # (NHL_DET_PASS_TIMER=1).
    target_sources(nhllegacy PRIVATE online/client/netplay/sim_sync_jobs.cpp)
    # Netcode determinism: cut-in input gate on sim-only state (on online, NHL_DET_CAMGATE=0/1).
    target_sources(nhllegacy PRIVATE online/client/netplay/sim_camera_gate.cpp)
    # Netcode determinism: main RNG re-seeded per A tick in online matches (NHL_DET_SIMRNG=0 off).
    target_sources(nhllegacy PRIVATE online/client/netplay/sim_rng.cpp)
    # Engine free: free(NULL) short-cut + corrupt allocator report (shared/runtime/heap_guard.cpp).
    target_sources(nhllegacy PRIVATE shared/runtime/heap_guard.cpp)
    # Front-end script value stack: skip calls through freed objects (shared/runtime/script_stack_guard.cpp).
    target_sources(nhllegacy PRIVATE shared/runtime/script_stack_guard.cpp)

    target_link_libraries(nhllegacy PRIVATE ws2_32)
    message(STATUS "nhllegacy: Vulkan backend gate ENABLED (NHL_HAVE_VULKAN_BACKEND)")
endif()

# High-cut engine (H-2): vendored plume RHI (MIT, third_party/plume). Built as a
# static lib in its own directory scope (C++17, its own backends) and linked into
# nhllegacy so shared/gpu/hooks/plume_present.cpp can drive an in-process plume swapchain
# from the intercepted guest Present. Same add_subdirectory pattern proven by the
# standalone shared/gpu/smoke build.
add_subdirectory(third_party/plume ${CMAKE_BINARY_DIR}/plume_build)
target_link_libraries(nhllegacy PRIVATE plume d3d12 dxgi dxguid)

# High-cut C-1: compile the bring-up triangle shader to SPIR-V (+DXIL) via plume's own
# dxc-fetch + embed cmake. Generates ${CMAKE_BINARY_DIR}/shaders/triangle{Vert,Frag}.hlsl.
# spirv.h (blobs triangle{Vert,Frag}BlobSPIRV) and adds the embedded .c to nhllegacy +
# ${CMAKE_BINARY_DIR} to its include path, so shared/gpu/hooks/plume_present.cpp can render real
# geometry (proves plume's pipeline/vertex-buffer/draw path beyond the H-2 clears). The
# REAL path-C engine generates SPIR-V at runtime from Xenos ucode via the SDK
# SpirvShaderTranslator; this hardcoded triangle is bring-up only.
include(third_party/plume/examples/cmake/PlumeShaders.cmake)
plume_shaders_init()
plume_compile_vertex_shader(nhllegacy
    "${CMAKE_CURRENT_SOURCE_DIR}/shared/gpu/hooks/shaders/triangle.hlsl" triangleVert VSMain)
plume_compile_pixel_shader(nhllegacy
    "${CMAKE_CURRENT_SOURCE_DIR}/shared/gpu/hooks/shaders/triangle.hlsl" triangleFrag PSMain)
# C-3a: zero-input solid-color PS to pair with a translated Xenos VS for pipeline creation.
plume_compile_pixel_shader(nhllegacy
    "${CMAKE_CURRENT_SOURCE_DIR}/shared/gpu/hooks/shaders/solid.hlsl" solidFrag PSMain)

# High-cut path C (P-1): vendor glslang for the Xenos->SPIR-V translator PORT. The SDK's
# spirv_builder.h / spirv_translator.h ARE Xenia's (they extend glslang's spv::Builder) but the
# implementation is not shipped, so P-2 ports Xenia's translator + spirv_builder .cc, which need
# glslang's SPIRV backend. P-1 proves glslang builds+links in this clang/MSVC env and that the
# SDK header compiles against it. Build only what we need (no GLSL binaries/tests/optimizer).
include(FetchContent)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)        # skip the SPIRV-Tools optimizer dependency for now
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glslang
    GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
    GIT_TAG 14.3.0)
FetchContent_MakeAvailable(glslang)
# High-cut path C (P-3): glslang 14.3.0's Builder::createAccessChain derives its result type
# from the STATEFUL accessChain (getResultingAccessChainType), but Xenia's Xenos->SPIR-V
# translator calls createAccessChain directly with explicit base+offsets and never configures
# the stateful chain (it targets older, stateless glslang) -> NoResult assert at runtime. Patch
# createAccessChain to compute the type statelessly from base+offsets. glslang's own internal
# caller (collapseAccessChain) passes accessChain.base/indexChain, so it yields the identical
# type and is unaffected. Idempotent (guarded by the "nhl high-cut P-3" marker), so it is safe
# to re-run on every configure. See documentation/archive/highcut-c-plume-renderer-plan.md.
set(_glslang_spvbuilder "${glslang_SOURCE_DIR}/SPIRV/SpvBuilder.cpp")
file(READ "${_glslang_spvbuilder}" _spvbuilder_src)
string(FIND "${_spvbuilder_src}" "nhl high-cut P-3" _spvbuilder_patched)
if(_spvbuilder_patched EQUAL -1)
  string(REPLACE
    "    Id typeId = getResultingAccessChainType();"
[[    Id typeId = getTypeId(base); /* nhl high-cut P-3: stateless access-chain type */
    typeId = getContainedTypeId(typeId);
    for (int nhl_i = 0; nhl_i < (int)offsets.size(); ++nhl_i)
        typeId = isStructType(typeId) ? getContainedTypeId(typeId, getConstantScalar(offsets[nhl_i]))
                                      : getContainedTypeId(typeId, offsets[nhl_i]);]]
    _spvbuilder_src "${_spvbuilder_src}")
  file(WRITE "${_glslang_spvbuilder}" "${_spvbuilder_src}")
  message(STATUS "high-cut P-3: patched glslang createAccessChain (stateless)")
else()
  message(STATUS "high-cut P-3: glslang createAccessChain already patched")
endif()
# The SPIRV target provides spv::Builder (glslang's SPIR-V backend). Adding the glslang source
# root to the include path makes the SDK's `#include <SPIRV/SpvBuilder.h>` resolve.
target_link_libraries(nhllegacy PRIVATE SPIRV)
target_include_directories(nhllegacy PRIVATE "${glslang_SOURCE_DIR}")

# snappy (for .xtr trace decompression in the in-host replay mode). Statically
# linked into rexruntime.dll but not re-exported, so link it directly; lib name
# is config-specific. SDK lib dir derived from the package config location.
get_filename_component(_rexsdk_lib "${rexglue_DIR}/../.." ABSOLUTE)
target_link_libraries(nhllegacy PRIVATE
    $<$<CONFIG:Debug>:${_rexsdk_lib}/snappyd.lib>
    $<$<CONFIG:RelWithDebInfo>:${_rexsdk_lib}/snappyrd.lib>
    $<$<CONFIG:Release>:${_rexsdk_lib}/snappy.lib>
    $<$<CONFIG:MinSizeRel>:${_rexsdk_lib}/snappy.lib>
)

# rex/ui/renderdoc_api.h does `#include <renderdoc_app.h>`, which lives in the
# SDK's include/renderdoc subdir (not on the default -isystem include path). Add
# it so the beta backend's programmatic RenderDoc capture (NHL_BETA_RENDERDOC) can
# bracket the takeover frame.
target_include_directories(nhllegacy PRIVATE "${_rexsdk_lib}/../include/renderdoc")

# Runtime .dds -> .rx2 texture conversion: link the Rust static lib built from
# nhl-database-studio/crates/tdb-rx2-ffi (reuses the proven tdb-rx2 format code
# rather than re-porting the tiling/byte-swap/descriptor math into C++).
# Build it with: cargo build -p tdb-rx2-ffi --release   (in nhl-database-studio)
# and pass its path (the build scripts take it from the RX2FFI_LIB environment variable).
# Release builds set NHLLEGACY_REQUIRE_RX2FFI: without the lib the game silently ignores
# players' loose .dds textures.
set(RX2FFI_LIB "" CACHE FILEPATH "Path to the tdb-rx2-ffi static library")
option(NHLLEGACY_REQUIRE_RX2FFI "Fail the configure when tdb-rx2-ffi is missing" OFF)
if(WIN32 AND EXISTS "${RX2FFI_LIB}")
    target_compile_definitions(nhllegacy PRIVATE NHLLEGACY_HAVE_RX2FFI=1)
    # Rust staticlib pulls in these Windows system libs.
    target_link_libraries(nhllegacy PRIVATE "${RX2FFI_LIB}"
        ntdll userenv ws2_32 dbghelp bcrypt advapi32)
elseif(NHLLEGACY_REQUIRE_RX2FFI)
    message(FATAL_ERROR "tdb-rx2-ffi not found at '${RX2FFI_LIB}': set RX2FFI_LIB to "
                        "tdb_rx2_ffi.lib (cargo build -p tdb-rx2-ffi --release in nhl-database-studio)")
else()
    message(WARNING "tdb-rx2-ffi not found at ${RX2FFI_LIB}; loose .dds texture "
                    "override disabled (build it: cargo build -p tdb-rx2-ffi --release)")
endif()

# Offline trace replay tooling (renderer plan, Phase 4).
# Self-written .xtr player: the SDK's TraceDump/TracePlayer/TraceReader are NOT
# exported from rexruntime.dll, so tools/replay parses the trace itself and
# drives it through the *exported* CommandProcessor API (ExecutePacket /
# RestoreRegisters / RestoreEdramSnapshot) on a headless Runtime + our backend.
option(NHLLEGACY_BUILD_TRACE_TOOLS "Build the offline .xtr replay tool (nhl-trace-replay)" ON)
if(NHLLEGACY_BUILD_TRACE_TOOLS AND WIN32)
    add_subdirectory(tools/replay)
endif()

set_source_files_properties(shared/frontend/favorite_schedule.cpp online/client/profile/name_tags.cpp online/client/profile/account.cpp online/client/social/discord_presence.cpp PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/third_party/rexglue-sdk/thirdparty/tomlplusplus/vendor")
target_link_libraries(nhllegacy PRIVATE winhttp)
# timeBeginPeriod (shared/performance/cpu_affinity.cpp).
target_link_libraries(nhllegacy PRIVATE winmm)

# The VP6 movie bridge (shared/media/vp6_bridge.cpp) runs ffmpeg.exe from beside the game;
# without it the guest's own decoder draws the EA stinger, matchup intro and replay
# wipes as green blocks. Releases bundle it (tools/release/package_online.ps1); copy it into
# dev/test builds too when tools/release/fetch_ffmpeg.ps1 has fetched it.
set(NHL_FFMPEG_EXE "${CMAKE_SOURCE_DIR}/tools/release/vendor/ffmpeg/ffmpeg.exe")
if(EXISTS "${NHL_FFMPEG_EXE}")
    add_custom_command(TARGET nhllegacy POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NHL_FFMPEG_EXE}"
                "$<TARGET_FILE_DIR:nhllegacy>")
else()
    message(STATUS "ffmpeg.exe not fetched (tools/release/fetch_ffmpeg.ps1): VP6 movies use the guest decoder")
endif()

if(WIN32)
    enable_language(RC)
    set(RINKSIDE_BRANDING "${CMAKE_CURRENT_SOURCE_DIR}/shared/assets/branding")
    configure_file(shared/assets/branding/branding.rc.in "${CMAKE_CURRENT_BINARY_DIR}/branding.rc" @ONLY)
    target_sources(nhllegacy PRIVATE shared/frontend/branding_assets.cpp shared/input/ps_buttons.cpp "${CMAKE_CURRENT_BINARY_DIR}/branding.rc")
    set(RINKSIDE_MODERN_LOGOS "${CMAKE_CURRENT_SOURCE_DIR}/shared/assets/modern-teams")
    configure_file(shared/assets/modern-teams/logos.rc.in "${CMAKE_CURRENT_BINARY_DIR}/modern_team_logos.rc" @ONLY)
    target_sources(nhllegacy PRIVATE shared/frontend/modern_team_assets.cpp "${CMAKE_CURRENT_BINARY_DIR}/modern_team_logos.rc")
    target_link_libraries(nhllegacy PRIVATE windowscodecs ole32)
endif()

# One precompiled header for the hand-written sources: most of their compile time
# went to parsing the 4 MB generated nhllegacy_init.h and the SDK and STL headers
# again in every file (documentation/workflows/build-speed-src.md). Generated sources skip it, so their
# compile commands and compiler-cache entries stay as they were. So do the sources
# in _nhl_no_pch_regex: the PCH changes their code (it defines _Fenv1 in files that
# never included <fenv.h>, or moves a macro such as _MM_HINT_T0 ahead of
# <windows.h>; rinksave/upgrade.cpp, the PWHL save converter, has a function named small, a macro
# there). The rest also get shared/app/pch_fixup.h (see there). Kept last so it sees
# every source.
target_precompile_headers(nhllegacy PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:<algorithm$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<atomic$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<chrono$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<cstdint$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<cstdio$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<cstdlib$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<cstring$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<filesystem$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<fstream$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<memory$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<mutex$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<string$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<thread$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<unordered_map$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/logging.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/hook.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/types.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/cvar.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/runtime.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/system/kernel_state.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<rex/graphics/graphics_system.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/nhllegacy_init.h>")
set(_nhl_no_pch_regex "(^|/)(account|chat|cpu_affinity|cpu_sampler|dev_watch|favorite_schedule|hang_watchdog|image_dump|injection_registry|live_score|modern_team_assets|name_tags|netplay|nhl_lobby_pictures|nhl_rating_card|plume_present|present_grade_compat|rinksave/upgrade|shader_seed|spirv_builder|vp6_bridge|windowed_app_main_win)[.](cpp|cc)$")
get_target_property(_nhl_pch_sources nhllegacy SOURCES)
list(FILTER _nhl_pch_sources INCLUDE REGEX "[.](cpp|cc)$")
list(REMOVE_ITEM _nhl_pch_sources ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES})
set(_nhl_no_pch ${_nhl_pch_sources})
list(FILTER _nhl_no_pch INCLUDE REGEX "${_nhl_no_pch_regex}")
list(FILTER _nhl_pch_sources EXCLUDE REGEX "${_nhl_no_pch_regex}")
set_source_files_properties(${REXGLUE_ENTRYPOINT_GENERATED_SOURCES} ${_nhl_no_pch} PROPERTIES
    SKIP_PRECOMPILE_HEADERS ON)
set_property(SOURCE ${_nhl_pch_sources} APPEND PROPERTY
    COMPILE_OPTIONS -include "${CMAKE_CURRENT_SOURCE_DIR}/shared/app/pch_fixup.h")

# Dev build: line tables only for the generated sources, which were most of its
# compile time. Stack traces keep function names and line numbers; locals and
# types go. The code is the same (documentation/workflows/build-speed-src.md).
if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    set_property(SOURCE ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES} APPEND PROPERTY
        COMPILE_OPTIONS -gline-tables-only)
endif()
