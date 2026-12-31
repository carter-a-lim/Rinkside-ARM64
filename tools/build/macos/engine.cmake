# The Metal SDK needs its own generated functions and host adapters.
target_sources(nhllegacy PRIVATE ${RINKSIDE_CORE_SOURCES} ${RINKSIDE_GAME_SOURCES})
foreach(patch IN ITEMS pwhl guard)
    if(patch STREQUAL "guard")
        set(script guard_patch)
    else()
        set(script pwhl)
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${patch}_patched.gen.cpp")
    add_custom_command(OUTPUT "${output}"
        COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/tools/codegen/${script}_gen.py" --out "${output}"
        DEPENDS tools/codegen/${script}_gen.py tools/codegen/${script}_sites.py tools/codegen/gmc32_gen.py
                ${recomp_units} VERBATIM)
    target_sources(nhllegacy PRIVATE "${output}")
endforeach()

# Supply dependencies formerly provided by the Windows precompiled header.
function(mac_include header)
    set_property(SOURCE ${ARGN} APPEND PROPERTY COMPILE_OPTIONS "-include;${header}")
endfunction()
mac_include(shared/app/macos/guest_access.h online/client/netplay/sim_rng.cpp
    online/client/hut/hut_boosts.cpp online/client/hut/hut_coins.cpp
    online/client/hut/hut_favorite.cpp online/client/hut/hut_goalie.cpp
    online/client/hut/hut_legacy.cpp)
mac_include(rex/system/kernel_state.h offline/rosters/save_migration.cpp offline/pwhl/save_migration.cpp
    online/client/spectating/observer.cpp online/client/spectating/observer_session.cpp online/client/spectating/midjoin_report.cpp
    online/client/spectating/midjoin_scouting.cpp shared/runtime/contact_stack_guard.cpp)
set_source_files_properties(online/client/diagnostics/probe_digest.cpp PROPERTIES COMPILE_DEFINITIONS "_getpid=getpid")
mac_include(shared/app/macos/guest_access.h online/client/spectating/c1_capture.cpp
    online/client/spectating/midjoin.cpp online/client/spectating/midjoin_probe.cpp
    online/client/spectating/midjoin_report.cpp online/client/spectating/midjoin_scouting.cpp online/client/lobby/session_settings.cpp
    online/client/diagnostics/desync_trace.cpp online/client/gm-connected/gmc_fixes.cpp)
mac_include(shared/app/macos/guest_access.h online/client/spectating/observer_join.cpp
    online/client/spectating/observer_feed.cpp online/client/spectating/observer_camera.cpp
    online/client/spectating/observer_session.cpp)

target_sources(nhllegacy PRIVATE shared/app/macos/community.mm)
set_source_files_properties(shared/app/macos/community.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
target_include_directories(nhllegacy PRIVATE "${REXSDK_DIR}/thirdparty/inja/third_party/include/nlohmann")
target_link_libraries(nhllegacy PRIVATE "-framework ImageIO" curl)

# NEON is part of the Apple Silicon baseline.
set(OPUS_MAY_HAVE_NEON OFF CACHE BOOL "" FORCE)
set(OPUS_PRESUME_NEON ON CACHE BOOL "" FORCE)
include(tools/build/opus.cmake)
target_sources(nhllegacy PRIVATE shared/app/macos/voice.mm)
target_link_libraries(nhllegacy PRIVATE opus "-framework AVFoundation")
# Opus 1.5.2 hides declarations behind MAY_HAVE even when PRESUME is set.
# Apple Silicon needs these declarations but no runtime CPU detection.
target_compile_definitions(opus PRIVATE OPUS_ARM_MAY_HAVE_NEON OPUS_ARM_MAY_HAVE_NEON_INTR)

# Check the inventory at configure time. Never silently compile a new file
# from a glob. The two shipping targets should select it in engine.cmake.
set(classified
    offline/pwhl/pwhl_patched.gen.cpp
    online/client/gm-connected/gmc32_patched.gen.cpp
    shared/gameplay/goalie_interference.gen.cpp
    shared/runtime/guard_patched.gen.cpp
    shared/runtime/kernel_stubs.cpp
    online/client/diagnostics/score_probe.cpp
    # Only the Vulkan HUT overlay consumes these two files.
    online/client/hut/hut_pictures.cpp
    online/client/hut/hut_site.cpp
    online/client/match/attention.cpp
    online/client/network/http_session.cpp
    online/client/social/discord_presence.cpp
    online/client/social/voice_wasapi.cpp
    online/client/spectating/rink_feed.cpp
    shared/input/input_block.cpp
    shared/input/menu_kbm.cpp
    shared/media/anim_decode.cpp
    shared/media/composite_readback.cpp
    shared/media/present_grade_compat.cpp
    shared/media/shader_seed.cpp
    shared/media/vp6_bridge.cpp
    shared/media/vp6_hooks.cpp
    shared/performance/cpu_affinity.cpp
    shared/performance/frame_pacing.cpp)
foreach(area IN ITEMS offline online/client shared/frontend shared/gameplay shared/runtime
                      shared/rosters shared/profile shared/input shared/media shared/performance)
    file(GLOB_RECURSE units CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/${area}/*.cpp" "${CMAKE_SOURCE_DIR}/${area}/*.cc")
    list(REMOVE_ITEM units ${RINKSIDE_CORE_SOURCES} ${RINKSIDE_GAME_SOURCES} ${classified})
    list(FILTER units EXCLUDE REGEX "^online/client/ui/nhl_") # Vulkan overlay implementations
    if(units)
        message(FATAL_ERROR "Unassigned engine files: ${units}. Add to tools/build/engine.cmake or document the platform exception.")
    endif()
endforeach()
