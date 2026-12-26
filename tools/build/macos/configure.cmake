# Apple Silicon uses the Metal branch of ReXGlue and a separate entry point.
if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    message(FATAL_ERROR "Configure for arm64 with tools/build/macos/build.sh")
endif()
set(REXGLUE_USE_METAL ON)
set(REXGLUE_USE_VULKAN OFF)
set(REXGLUE_ENABLE_TRACY OFF CACHE BOOL "")
# SDL has Objective-C sources. Enable both languages before the SDK configures SDL.
enable_language(OBJC OBJCXX)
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
target_include_directories(nhllegacy PRIVATE shared/app/macos/compat "${REXSDK_DIR}/thirdparty/xxHash")
set_source_files_properties(offline/franchise/live_data.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${REXSDK_DIR}/thirdparty/tomlplusplus/vendor")
target_link_libraries(nhllegacy PRIVATE SDL3::SDL3-shared fmt::fmt rexxenos rexgpu-xenos-metal curl
    "-framework AppKit" "-framework CoreGraphics" "-framework CoreFoundation")
set_source_files_properties(online/client/social/friends_invites.cpp online/client/social/local_guests.cpp online/client/network/xnet.cpp online/client/network/datagrams.cpp
    PROPERTIES INCLUDE_DIRECTORIES "${REXSDK_DIR}/src")

# Producer of the iOS precompiled shader store: a macOS host tool that runs the
# warmup shader set through the same DXBC -> DXIL -> metallib chain the macOS
# backend uses and writes a MetalPipelineStorage title directory. Only the iOS
# host configure asks for it (tools/build/ios/build.sh passes
# -DRINKSIDE_SHADER_PRECOMPILE=ON); the macOS game build leaves it off.
option(RINKSIDE_SHADER_PRECOMPILE "Build the iOS shader precompile tool" OFF)
if(RINKSIDE_SHADER_PRECOMPILE)
    find_library(RINKSIDE_DXILCONV_LIBRARY dxilconv HINTS "${REXGLUE_DXILCONV_LIBRARY_DIR}")
    find_library(RINKSIDE_METALIRCONVERTER_LIBRARY metalirconverter
        HINTS "${REXGLUE_METAL_SHADER_CONVERTER_DIR}/lib")
    if(NOT RINKSIDE_DXILCONV_LIBRARY OR NOT RINKSIDE_METALIRCONVERTER_LIBRARY)
        message(FATAL_ERROR
            "RINKSIDE_SHADER_PRECOMPILE needs libdxilconv and libmetalirconverter "
            "(REXGLUE_DXILCONV_LIBRARY_DIR / REXGLUE_METAL_SHADER_CONVERTER_DIR)")
    endif()
    add_executable(rinkside_shader_precompile
        tools/build/ios/precompile_shaders.mm
        "${REXSDK_DIR}/thirdparty/dxbc/DXBCChecksum.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/pipeline/shader/dxbc.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/pipeline/shader/dxbc_translator.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/pipeline/shader/dxbc_translator_alu.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/pipeline/shader/dxbc_translator_fetch.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/pipeline/shader/dxbc_translator_memexport.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/pipeline/shader/dxbc_translator_om.cpp"
        "${REXSDK_DIR}/src/gpu/xenos/metal/metal_shader.mm"
        "${REXSDK_DIR}/src/gpu/xenos/metal/metal_shader_converter.cc"
        "${REXSDK_DIR}/src/gpu/xenos/metal/dxbc_to_dxil_converter.cc"
        "${REXSDK_DIR}/src/gpu/xenos/metal/metal_pipeline_storage.mm")
    target_include_directories(rinkside_shader_precompile PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/shared/gpu/macos"
        "${REXSDK_DIR}/src"
        "${REXSDK_DIR}/include"
        "${REXSDK_DIR}"
        "${REXSDK_DIR}/thirdparty/xxHash"
        "${REXSDK_DIR}/thirdparty/dxc/include"
        "${REXSDK_DIR}/thirdparty/metal-shader-converter/include"
        "${REXGLUE_METAL_SHADER_CONVERTER_DIR}/include"
        "${REXGLUE_DXC_INCLUDE_DIR}"
        "${REXGLUE_DXC_INCLUDE_DIR}/dxc"
        "${REXGLUE_DXC_INCLUDE_DIR}/dxc/Support")
    target_compile_options(rinkside_shader_precompile PRIVATE
        -include "${REXSDK_DIR}/include/rex/graphics/metal/metal_upstream_compat.h"
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
        -Wno-error=shadow -Wno-error=int-in-bool-context -Wno-error=unused-variable
        -Wno-error=unused-but-set-variable -Wno-error=unused-parameter
        -Wno-error=undefined-bool-conversion -Wno-error=unused-private-field
        -Wno-error=missing-field-initializers -Wno-error=overloaded-virtual
        -Wno-error=unguarded-availability-new -Wno-error=macro-redefined
        -Wno-error=sign-compare -Wno-error=unused-function
        -Wno-error=logical-not-parentheses -Wno-error=enum-compare
        -Wno-error=deprecated-anon-enum-enum-conversion
        -Wno-error=deprecated-declarations)
    target_link_libraries(rinkside_shader_precompile PRIVATE
        rexgpu-xenos-base rexbase rexxenos rexgpu fmt::fmt xxHash::xxhash
        "${RINKSIDE_DXILCONV_LIBRARY}" "${RINKSIDE_METALIRCONVERTER_LIBRARY}"
        "-framework Metal" "-framework Foundation" "-framework QuartzCore")
    set_target_properties(rinkside_shader_precompile PROPERTIES
        BUILD_RPATH "${REXGLUE_DXILCONV_LIBRARY_DIR};${REXGLUE_METAL_SHADER_CONVERTER_DIR}/lib")
endif()
