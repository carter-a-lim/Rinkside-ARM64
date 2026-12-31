# Apple Silicon uses the Metal branch of ReXGlue and a separate entry point.
if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    message(FATAL_ERROR "Configure for arm64 with tools/build/macos/build.sh")
endif()
set(REXGLUE_USE_METAL ON)
set(REXGLUE_USE_VULKAN OFF)
set(REXGLUE_ENABLE_TRACY OFF CACHE BOOL "")
# SDL has Objective-C sources. Enable both languages before the SDK configures SDL.
enable_language(OBJC OBJCXX)
# XInput USB interfaces can be invisible to both GameController and IOHID.
# Link the bundled dylib directly so the app never searches Homebrew for it.
set(LibUSB_INCLUDE_PATH "${CMAKE_BINARY_DIR}/libusb")
set(LibUSB_LIBRARY "${LibUSB_INCLUDE_PATH}/libusb-1.0.0.dylib")
if(NOT EXISTS "${LibUSB_LIBRARY}")
    message(FATAL_ERROR "Run tools/build/macos/libusb.sh before configuring")
endif()
set(SDL_HIDAPI_LIBUSB ON)
set(SDL_HIDAPI_LIBUSB_SHARED OFF)
add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
target_include_directories(rexgpu-xenos-metal PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shared/gpu/macos")
target_link_libraries(rexgpu-xenos-metal PRIVATE rexkernel)

rexglue_project(nhllegacy_macos OUTPUT_DIR generated/default)
if(REXGLUE_ENTRYPOINT_GENERATED_SOURCES)
    # Avoid compiling 90k individual calls into a single Apple Clang function.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(registration "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/nhllegacy_register.cpp")
    set(splitter "${CMAKE_CURRENT_LIST_DIR}/registration.py")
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

set(replay_source "${CMAKE_CURRENT_BINARY_DIR}/macos_replay.gen.cpp")
add_custom_command(OUTPUT "${replay_source}"
    COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/tools/codegen/macos_replay_gen.py" --out "${replay_source}"
    DEPENDS tools/codegen/macos_replay_gen.py tools/codegen/gmc32_gen.py ${recomp_units}
    VERBATIM)

set(CMAKE_OBJCXX_STANDARD 23)
set_source_files_properties(shared/app/macos/social.mm shared/app/macos/chat_account.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
add_executable(nhllegacy shared/app/macos/main.cpp
    shared/input/menu_kbm.cpp
    shared/app/macos/frame_pacing.cpp
    shared/app/macos/social.mm
    shared/app/macos/chat_account.mm
    shared/app/macos/match.cpp
    shared/app/macos/league.cpp
    "${goalie_source}" "${replay_source}")
include("${CMAKE_CURRENT_LIST_DIR}/engine.cmake")
rexglue_setup_target(nhllegacy)
rinkside_guest_math()
target_include_directories(nhllegacy PRIVATE shared/app/macos/compat "${REXSDK_DIR}/thirdparty/xxHash")
set_source_files_properties(offline/franchise/live_data.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${REXSDK_DIR}/thirdparty/tomlplusplus/vendor")
target_link_libraries(nhllegacy PRIVATE SDL3::SDL3-shared fmt::fmt rexxenos rexgpu-xenos-metal curl
    "-framework AppKit" "-framework CoreGraphics" "-framework CoreFoundation")
set_source_files_properties(online/client/social/friends_invites.cpp online/client/social/local_guests.cpp online/client/network/xnet.cpp online/client/network/datagrams.cpp
    PROPERTIES INCLUDE_DIRECTORIES "${REXSDK_DIR}/src")
