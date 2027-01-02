# iOS cross-compile: the Metal SDK built as static archives linked into the app.
# The host (macOS) configure in out/ios-host runs codegen; this configure only
# compiles the runtime and the game for arm64-apple-ios.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(FATAL_ERROR "Configure for iOS with tools/build/ios/build.sh")
endif()
if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    message(FATAL_ERROR "Configure for arm64 with tools/build/ios/build.sh")
endif()
# package.sh assembles RinkSide.app from the plain executable; CMake's iOS
# platform module would otherwise wrap the target in nhllegacy.app.
set(CMAKE_MACOSX_BUNDLE OFF)
set(REXGLUE_USE_METAL ON)
set(REXGLUE_USE_VULKAN OFF)
set(REXGLUE_ENABLE_TRACY OFF CACHE BOOL "")
# SDL has Objective-C sources. Enable both languages before the SDK configures SDL.
enable_language(OBJC OBJCXX)
# Compile for the iOS 18 CPU floor (A12, ARMv8.3-A: LSE atomics, FP16) instead
# of AppleClang's apple-a10 default for an 18.0 deployment target, and schedule
# for the A16. The recompiled guest code emulates lwarx/stwcx. with a
# std::atomic compare_exchange, which is one casal with LSE and an LL/SC loop
# without.
add_compile_options(-mcpu=apple-a12 -mtune=apple-a16)
add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
if(NOT TARGET rexgpu-xenos-metal)
    message(FATAL_ERROR
        "rexgpu-xenos-metal was not configured. Set REXGLUE_METAL_SHADER_CONVERTER_DIR to the "
        "Metal Shader Converter root (it supplies include/metal_irconverter_runtime.h).")
endif()
target_include_directories(rexgpu-xenos-metal PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shared/gpu/macos")
target_link_libraries(rexgpu-xenos-metal PRIVATE rexkernel)

# Same generated/default folder the host configure writes; rexglue_project
# skips the codegen target on iOS and only includes sources.cmake.
rexglue_project(nhllegacy_macos OUTPUT_DIR generated/default)
if(REXGLUE_ENTRYPOINT_GENERATED_SOURCES)
    # Avoid compiling 90k individual calls into a single Apple Clang function.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(registration "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/nhllegacy_register.cpp")
    set(splitter "${CMAKE_CURRENT_SOURCE_DIR}/tools/build/macos/registration.py")
    set(table "${CMAKE_CURRENT_BINARY_DIR}/nhllegacy_registration_table.cpp")
    add_custom_command(OUTPUT "${table}"
        COMMAND Python3::Interpreter "${splitter}" "${registration}" "${table}"
        DEPENDS "${registration}" "${splitter}" VERBATIM)
    list(REMOVE_ITEM REXGLUE_ENTRYPOINT_GENERATED_SOURCES "${registration}")
    list(APPEND REXGLUE_ENTRYPOINT_GENERATED_SOURCES "${table}")
endif()

# The Metal SDK emits different register and SIMD helpers. Apply the same
# checked gameplay change to this SDK's code instead of using the PC output.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(goalie_source "${CMAKE_CURRENT_BINARY_DIR}/goalie_interference.gen.cpp")
file(GLOB recomp_units CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/generated/default/nhllegacy_recomp.*.cpp")
add_custom_command(OUTPUT "${goalie_source}"
    COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/tools/codegen/goalie_interference_gen.py" --out "${goalie_source}"
    DEPENDS tools/codegen/goalie_interference_gen.py tools/codegen/gmc32_gen.py ${recomp_units}
    VERBATIM)

set(replay_source "${CMAKE_CURRENT_BINARY_DIR}/ios_replay.gen.cpp")
add_custom_command(OUTPUT "${replay_source}"
    COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/tools/codegen/macos_replay_gen.py" --out "${replay_source}"
    DEPENDS tools/codegen/macos_replay_gen.py tools/codegen/gmc32_gen.py ${recomp_units}
    VERBATIM)

set(CMAKE_OBJCXX_STANDARD 23)
# RinkSide full-screen front end on the SDK's ImGui overlay (shared/app/ios/frontend.cpp):
# the PC fullscreen menu (mode select, team + side select, match loading) with touch
# input. Off by default: the build behaves exactly as before.
option(RINKSIDE_IOS_FRONTEND "RinkSide full-screen front end on the iOS ImGui overlay" OFF)
set(RINKSIDE_IOS_FRONTEND_SOURCES)
if(RINKSIDE_IOS_FRONTEND)
    set(RINKSIDE_IOS_FRONTEND_SOURCES
        shared/app/ios/frontend.cpp
        shared/app/ios/frontend_bg.cpp
        online/client/ui/nhl_lobby_pictures.cpp)
endif()
set_source_files_properties(shared/app/macos/chat_account.mm shared/app/macos/community.mm
    shared/app/ios/social_ios.mm shared/app/ios/touch_overlay.mm shared/app/ios/touch_pad.mm
    shared/app/ios/install_shell.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
add_executable(nhllegacy shared/app/macos/main.cpp
    shared/runtime/kernel_stubs.cpp
    shared/app/fast_boot.cpp
    shared/input/menu_kbm.cpp
    shared/app/macos/frame_pacing.cpp
    shared/app/ios/social_ios.mm
    shared/app/ios/touch_overlay.mm
    shared/app/ios/touch_pad.mm
    shared/app/ios/imgui_probe.cpp
    shared/app/ios/install_shell.mm
    shared/app/macos/chat_account.mm
    shared/app/macos/match.cpp
    shared/app/macos/league.cpp
    ${RINKSIDE_IOS_FRONTEND_SOURCES}
    "${goalie_source}" "${replay_source}")
include("${CMAKE_CURRENT_LIST_DIR}/engine.cmake")
rexglue_setup_target(nhllegacy NO_COPY)
target_include_directories(nhllegacy PRIVATE shared/app/macos/compat "${REXSDK_DIR}/thirdparty/xxHash"
    launcher/builder/include)
if(RINKSIDE_IOS_FRONTEND)
    # iOS stand-ins for the PC SDK's rex/ui headers the front end's file set uses.
    target_include_directories(nhllegacy PRIVATE shared/app/ios/frontend_compat)
    target_compile_definitions(nhllegacy PRIVATE RINKSIDE_IOS_FRONTEND=1)
endif()
# The ISO installer is the Rust builder (launcher/builder) built for
# aarch64-apple-ios as a static library; tools/build/ios/build.sh builds it or
# takes the CI artifact through RINKSIDE_IOS_BUILDER_LIB.
set(RINKSIDE_IOS_BUILDER_LIB "" CACHE FILEPATH "The nhl-legacy-builder iOS static library (libnhl_builder.a)")
if(NOT RINKSIDE_IOS_BUILDER_LIB OR NOT EXISTS "${RINKSIDE_IOS_BUILDER_LIB}")
    message(FATAL_ERROR
        "Set RINKSIDE_IOS_BUILDER_LIB to the aarch64-apple-ios libnhl_builder.a "
        "(tools/build/ios/build.sh builds it).")
endif()
target_link_libraries(nhllegacy PRIVATE SDL3::SDL3-static fmt::fmt rexxenos rexgpu-xenos-metal
    "${RINKSIDE_IOS_BUILDER_LIB}" "-liconv" "-framework Security" "-framework UniformTypeIdentifiers"
    "-framework UIKit" "-framework CoreGraphics" "-framework CoreFoundation" "-framework Foundation")
set_source_files_properties(online/client/social/friends_invites.cpp online/client/social/local_guests.cpp online/client/network/xnet.cpp online/client/network/datagrams.cpp
    PROPERTIES INCLUDE_DIRECTORIES "${REXSDK_DIR}/src")

# The SDK modules are static archives on iOS; each registers itself with the
# static module registry from an initializer in its module_entry.cpp, which the
# linker only keeps when the whole archive is loaded.
foreach(module IN ITEMS rexfilesystem rexapu rexhid rexui rexgpu rexxam rexxbdm rexkernel
                      rexgpu-xenos-metal rexui-sdl3 rexhid-sdl3 rexapu-sdl3)
    if(TARGET ${module})
        target_link_libraries(nhllegacy PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,${module}>")
    endif()
endforeach()
