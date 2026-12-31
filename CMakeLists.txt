# nhllegacy - ReXGlue Recompiled Project
#
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
# C is enabled for the plume shader-embed (.c blobs from plume_file_to_c); CXX is the project.
project(nhllegacy LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(tools/build/engine.cmake)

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
    ${RINKSIDE_CORE_SOURCES}
    online/client/network/http_session.cpp
    online/client/social/discord_presence.cpp
    shared/app/main.cpp
    shared/runtime/kernel_stubs.cpp
    shared/diagnostics/diag_hooks.cpp
    shared/media/vp6_hooks.cpp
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
    target_sources(nhllegacy PRIVATE ${RINKSIDE_GAME_SOURCES})
    target_compile_definitions(nhllegacy PRIVATE NHL_HAVE_VULKAN_BACKEND=1)
    # Compiled ONLY in the Vulkan build dir — links the SDK's Vulkan backend symbols
    # that the default (D3D12-only) SDK does not export.
    target_sources(nhllegacy PRIVATE shared/renderer/core/nhl_vk_backend.cpp shared/renderer/core/frame_log.cpp)
    # Our own renderer (NHL_DIRECT_RENDERER=1, off by default; documentation/renderer-direct.md).
    target_sources(nhllegacy PRIVATE shared/renderer/core/nhl_direct_backend.cpp shared/renderer/direct/command_reader.cpp
                                    shared/renderer/direct/known_pipelines.cpp shared/renderer/direct/renderer.cpp shared/renderer/direct/shader_converter.cpp
                                    shared/renderer/direct/shader_store.cpp shared/renderer/direct/texture.cpp)
    # In-game enhancements/settings overlay (Guide-button toggle + perf HUD +
    # supersampling). VK-gated: it reads the Vulkan fps tap and is only created
    # under NHL_VK_BACKEND. Uses the SDK ImGui drawer (rexui/imgui, already linked).
    target_sources(nhllegacy PRIVATE shared/renderer/core/nhl_overlay.cpp shared/renderer/core/nhl_overlay_lobbies.cpp
                                    shared/renderer/core/nhl_overlay_hut.cpp shared/renderer/core/nhl_overlay_hut_lineup.cpp
                                    online/client/hut/hut_site.cpp online/client/hut/hut_pictures.cpp)
    # In-game text chat box (online/client/social/chat.h); same drawer and input gate.
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_chat_overlay.cpp online/client/ui/nhl_join_chooser.cpp
                                    online/client/ui/nhl_spectator_menu.cpp)
    # Post-game rating summary card (rank icons, rating change, progress).
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_rating_card.cpp online/client/ui/nhl_rank_card.cpp)
    # EASHL scorer card (online/client/match/scorer_banner.h): a card over the scorer when a player scores; its backgrounds.
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_scorer_banner.cpp online/client/ui/nhl_scorer_card.cpp
                                    online/client/ui/nhl_scorer_backgrounds.cpp
                                    online/client/ui/nhl_name_colors.cpp
                                    online/client/ui/nhl_card_art.cpp
                                    online/client/ui/nhl_card_pictures.cpp
                                    online/client/ui/nhl_level_badge.cpp online/client/ui/nhl_level_card.cpp
                                    online/client/ui/nhl_progress_kit.cpp)
    # Players' pictures beside their gamertags on the menus (online/client/lobby/lobby_pictures.h).
    target_sources(nhllegacy PRIVATE online/client/ui/nhl_lobby_pictures.cpp)
    # Guest controller-input block while the overlay is open (overrides the guest
    # XamInputGetState import). VK-build-only so the default D3D12 build's input
    # path is unchanged.
    target_sources(nhllegacy PRIVATE shared/input/input_block.cpp)
    # Keyboard controls and menu mouse input (shared/input/menu_kbm.h).
    target_sources(nhllegacy PRIVATE shared/input/menu_kbm.cpp)
    # Scripted pad 0 + frame captures for unattended test runs (NHL_DEV_PAD).
    target_sources(nhllegacy PRIVATE shared/diagnostics/dev_pad.cpp)
    # Guest clock sped up from launch to the main menu (NHL_FAST_BOOT=<speed>), off by default.
    target_sources(nhllegacy PRIVATE shared/app/fast_boot.cpp)
    rinkside_guest_math()
    # Guest thread pacing probe (NHL_THREAD_PROBE=1), pass-through otherwise.
    target_sources(nhllegacy PRIVATE shared/diagnostics/thread_probe.cpp)
    # Menu latency and pacing probe (NHL_MENU_PROBE=1), off by default.
    target_sources(nhllegacy PRIVATE shared/diagnostics/menu_probe.cpp)
    # Native online (NHL_ONLINE=1): Xbox Live emulation for the game's own EA
    # Blaze online mode, played peer to peer against a private Blaze server.
    target_sources(nhllegacy PRIVATE online/client/match/attention.cpp)
    # In-game voice chat over the game tunnel (online/client/social/voice.h): WASAPI microphone and output,
    # Opus (fetched below, static).
    target_sources(nhllegacy PRIVATE online/client/social/voice_wasapi.cpp)
    include(tools/build/opus.cmake)
    target_link_libraries(nhllegacy PRIVATE opus ole32)
    # The website's live 2D rink, from an observer copy (NHL_RINK_FEED; documentation/online/spectating-design.md).
    target_sources(nhllegacy PRIVATE online/client/spectating/rink_feed.cpp)
    # GM Connected with 32 teams: the league code's changed functions (tools/codegen/gmc32_gen.py,
    # documentation/online/gmc-32-teams.md) and the switch they read.
    target_sources(nhllegacy PRIVATE online/client/gm-connected/gmc32_patched.gen.cpp)
    # Goalie interference is penalized only if a goal follows, humans as CPU (tools/codegen/goalie_interference_gen.py).
    target_sources(nhllegacy PRIVATE shared/gameplay/goalie_interference.gen.cpp)
    # PWHL expansion: the changed game functions (tools/codegen/pwhl_gen.py, documentation/game/pwhl.md); its
    # rules play offline only. overtime.cpp's penalty wrappers call two of them (pwhl_sub_*).
    # Saves from before it are converted at boot with the update's converter (offline/pwhl/save_convert.h).
    target_sources(nhllegacy PRIVATE offline/pwhl/pwhl_patched.gen.cpp)
    # Helmets/gloves: equipment composites read their own resolve, not the last player's.
    target_sources(nhllegacy PRIVATE shared/media/composite_readback.cpp)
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
    # Bounded screenshot/state pairs for intermittent visual transform defects.
    target_sources(nhllegacy PRIVATE shared/diagnostics/visual_integrity_diag.cpp)
    # Faceoff referee diagnostic (NHL_FACEOFF_DIAG=1): logs each centre draw and
    # captures a screenshot when the referee stays short of the dot.
    target_sources(nhllegacy PRIVATE shared/diagnostics/faceoff_diag.cpp)
    # Guest frame-rate cap (fps_cap setting / NHL_FPS_CAP), pass-through otherwise.
    target_sources(nhllegacy PRIVATE shared/performance/frame_pacing.cpp)
    # Pre-recorded shader/pipeline storage merged on boot (shader_seed.* by the exe).
    target_sources(nhllegacy PRIVATE shared/media/shader_seed.cpp)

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

set_source_files_properties(offline/franchise/live_data.cpp shared/frontend/favorite_schedule.cpp online/client/profile/name_tags.cpp online/client/profile/account.cpp online/client/hut/hut_site.cpp online/client/social/discord_presence.cpp PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/third_party/rexglue-sdk/thirdparty/tomlplusplus/vendor")
target_link_libraries(nhllegacy PRIVATE winhttp bcrypt)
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
    set(RINKSIDE_REFEREE_BANK "${CMAKE_CURRENT_SOURCE_DIR}/offline/presentation/referee.wav")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/referee.rc"
         CONTENT [=[RINKSIDE_REFEREE_VOICE RCDATA "@RINKSIDE_REFEREE_BANK@"
]=] @ONLY)
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/referee.rc" PROPERTY OBJECT_DEPENDS "${RINKSIDE_REFEREE_BANK}")
    target_sources(nhllegacy PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/referee.rc")
    set(RINKSIDE_BRANDING "${CMAKE_CURRENT_SOURCE_DIR}/shared/assets/branding")
    configure_file(shared/assets/branding/branding.rc.in "${CMAKE_CURRENT_BINARY_DIR}/branding.rc" @ONLY)
    target_sources(nhllegacy PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/branding.rc")
    set(RINKSIDE_MODERN_LOGOS "${CMAKE_CURRENT_SOURCE_DIR}/shared/assets/modern-teams")
    configure_file(shared/assets/modern-teams/logos.rc.in "${CMAKE_CURRENT_BINARY_DIR}/modern_team_logos.rc" @ONLY)
    target_sources(nhllegacy PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/modern_team_logos.rc")
    # The painted card backgrounds (online/client/ui/nhl_card_art.h): one resource each, CARD_<ID>.
    file(GLOB RINKSIDE_CARD_ART CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shared/assets/card-art/*.jpg")
    set(RINKSIDE_CARD_ART_RC "")
    foreach(card IN LISTS RINKSIDE_CARD_ART)
        get_filename_component(card_id "${card}" NAME_WE)
        string(TOUPPER "CARD_${card_id}" card_resource)
        string(APPEND RINKSIDE_CARD_ART_RC "${card_resource} RCDATA \"${card}\"\n")
    endforeach()
    # The level badges' emblems (online/client/ui/nhl_level_badge.h): BADGE_<TIER>.
    file(GLOB RINKSIDE_BADGE_ART CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shared/assets/level-badges/*.png")
    foreach(badge IN LISTS RINKSIDE_BADGE_ART)
        get_filename_component(badge_id "${badge}" NAME_WE)
        string(TOUPPER "BADGE_${badge_id}" badge_resource)
        string(APPEND RINKSIDE_CARD_ART_RC "${badge_resource} RCDATA \"${badge}\"\n")
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/card_art.rc" CONTENT "${RINKSIDE_CARD_ART_RC}" @ONLY)
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/card_art.rc" PROPERTY OBJECT_DEPENDS "${RINKSIDE_CARD_ART};${RINKSIDE_BADGE_ART}")
    target_sources(nhllegacy PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/card_art.rc")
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
set(_nhl_no_pch_regex "(^|/)(account|chat|cpu_affinity|cpu_sampler|dev_watch|favorite_schedule|hang_watchdog|image_dump|injection_registry|live_data|live_score|modern_team_assets|name_tags|netplay|nhl_lobby_pictures|nhl_rating_card|plume_present|present_grade_compat|rinksave/upgrade|shader_seed|spirv_builder|vp6_bridge|windowed_app_main_win)[.](cpp|cc)$")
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

# Profile-guided optimization: a profile captured by tools/e2e/pgo_capture.ps1 (_build_vk_opt.bat
# passes tools/build/pgo/nhllegacy.profdata when it exists). It only steers inlining, layout and
# register use. Static functions are named without their source path, so the profile fits any
# checkout. A new profile rebuilds every source. Functions changed since the capture are built as
# without a profile; a profile this clang cannot read is left out with a warning.
# nhl_profile_id.txt names the compiler and the generated code (file names and sizes) of a build;
# pgo_capture.ps1 stores it beside the profile, so a stale profile is reported here.
set(NHLLEGACY_PGO_PROFILE "" CACHE FILEPATH "Merged .profdata to optimize the game with")
set(_nhl_profile_id "")
foreach(_f IN LISTS REXGLUE_ENTRYPOINT_GENERATED_SOURCES)
    get_filename_component(_n "${_f}" NAME)
    get_filename_component(_f "${_f}" ABSOLUTE)
    file(SIZE "${_f}" _s)
    string(APPEND _nhl_profile_id "${_n}:${_s};")
endforeach()
string(SHA256 _nhl_profile_id "${_nhl_profile_id}")
string(REGEX MATCH "^[0-9]+" _v "${CMAKE_CXX_COMPILER_VERSION}")
set(_nhl_profile_id "clang ${_v} code ${_nhl_profile_id}")
file(WRITE "${CMAKE_BINARY_DIR}/nhl_profile_id.txt" "${_nhl_profile_id}\n")
set(_nhl_pgo_ok OFF)
if(NHLLEGACY_PGO_PROFILE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    file(WRITE "${CMAKE_BINARY_DIR}/pgo_check.cpp" "int main() { return 0; }\n")
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -O2 "-fprofile-use=${NHLLEGACY_PGO_PROFILE}"
        -c "${CMAKE_BINARY_DIR}/pgo_check.cpp" -o "${CMAKE_BINARY_DIR}/pgo_check.obj"
        RESULT_VARIABLE _r OUTPUT_QUIET ERROR_VARIABLE _e)
    if(_r EQUAL 0)
        set(_nhl_pgo_ok ON)
        set(_id "")
        if(EXISTS "${NHLLEGACY_PGO_PROFILE}.id")
            file(STRINGS "${NHLLEGACY_PGO_PROFILE}.id" _id LIMIT_COUNT 1)
        endif()
        if(_id STREQUAL _nhl_profile_id)
            message(STATUS "PGO: ${NHLLEGACY_PGO_PROFILE}")
        else()
            message(WARNING "PGO: the profile was captured from other generated code or another clang "
                "(${_id}; this build: ${_nhl_profile_id}). Changed functions are built without it; "
                "recapture with tools/e2e/pgo_capture.ps1.")
        endif()
    else()
        message(WARNING "PGO: building without the profile, this clang cannot use it: ${_e}")
    endif()
endif()
if(_nhl_pgo_ok)
    target_compile_options(nhllegacy PRIVATE "-fprofile-use=${NHLLEGACY_PGO_PROFILE}"
        "SHELL:-mllvm -static-func-full-module-prefix=false"
        -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date)
    get_target_property(_nhl_pgo_sources nhllegacy SOURCES)
    list(FILTER _nhl_pgo_sources INCLUDE REGEX "[.](cpp|cc|c)$")
    set_property(SOURCE ${_nhl_pgo_sources} APPEND PROPERTY OBJECT_DEPENDS "${NHLLEGACY_PGO_PROFILE}")
endif()

# Dev build: line tables only for the generated sources, which were most of its
# compile time. Stack traces keep function names and line numbers; locals and
# types go. The code is the same (documentation/workflows/build-speed-src.md).
if(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    set_property(SOURCE ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES} APPEND PROPERTY
        COMPILE_OPTIONS -gline-tables-only)
endif()
