# Command line tool for the direct renderer. Builds alone, without the game or the ReXGlue SDK:
#   cmake -G Ninja -S shared/renderer/direct -B out/dr/tool -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake_minimum_required(VERSION 3.25)
project(nhl_direct_renderer CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(nhl_direct STATIC command_reader.cpp known_pipelines.cpp shader_converter.cpp shader_store.cpp texture.cpp trace.cpp)
target_compile_options(nhl_direct PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_compile_definitions(nhl_direct PUBLIC _CRT_SECURE_NO_WARNINGS)

# The tool compiles and runs shaders, so it needs the Vulkan SDK. Its bin folder must be on PATH.
find_package(Vulkan REQUIRED)
get_filename_component(VULKAN_LIBRARY_FOLDER "${Vulkan_LIBRARY}" DIRECTORY)
add_executable(direct_tool renderer.cpp tool/main.cpp tool/compile.cpp tool/gpu.cpp tool/render.cpp tool/shader_results.cpp tool/shaders.cpp tool/survey.cpp tool/textures.cpp)
target_compile_options(direct_tool PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_compile_definitions(direct_tool PRIVATE SPIRV_TOOLS_SHAREDLIB)
target_link_directories(direct_tool PRIVATE "${VULKAN_LIBRARY_FOLDER}")
target_link_libraries(direct_tool PRIVATE nhl_direct Vulkan::Vulkan shaderc_shared SPIRV-Tools-shared)
