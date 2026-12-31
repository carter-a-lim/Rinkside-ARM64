# The offscreen check and the SDK driver must link the same shader compilers.
# Default to static libraries in the build tree. No Homebrew runtime is needed.
set(shader_libraries glslang glslang-default-resource-limits spirv-cross-msl spirv-cross-glsl spirv-cross-core)
if(RINKSIDE_METAL4_PREFIX)
  # Explicit local installation for offline builders.
  target_include_directories(rinkside_metal4 PRIVATE
    "${RINKSIDE_METAL4_PREFIX}/include" "${RINKSIDE_METAL4_PREFIX}/include/spirv_cross")
  foreach(name IN LISTS shader_libraries)
    find_library(lib NAMES ${name} PATHS "${RINKSIDE_METAL4_PREFIX}/lib" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    target_link_libraries(rinkside_metal4 PRIVATE "${lib}")
    string(APPEND link_files "${lib}\n")
    unset(lib)
  endforeach()
else()
  include(FetchContent)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  set(BUILD_SHARED_LIBS OFF)
  set(BUILD_EXTERNAL OFF)
  set(GLSLANG_TESTS OFF)
  set(ENABLE_GLSLANG_BINARIES OFF)
  set(ENABLE_OPT OFF)
  set(ENABLE_HLSL OFF)
  set(SPIRV_CROSS_CLI OFF)
  set(SPIRV_CROSS_ENABLE_TESTS OFF)
  set(SPIRV_CROSS_SKIP_INSTALL ON)
  FetchContent_Declare(glslang
    URL https://codeload.github.com/KhronosGroup/glslang/tar.gz/refs/tags/16.7.0
    URL_HASH SHA256=68b6beb0d4575fdac61b0530a46a427993543124f751fd08954048b4bf6ec04e)
  FetchContent_Declare(spirv_cross
    URL https://codeload.github.com/KhronosGroup/SPIRV-Cross/tar.gz/refs/tags/vulkan-sdk-1.4.328.1
    URL_HASH SHA256=5b1149927e40a67396b440711543a3b1f9d004c844ca7293582a72c01cb69756)
  FetchContent_MakeAvailable(glslang spirv_cross)
  configure_file("${glslang_SOURCE_DIR}/LICENSE.txt" licenses/glslang-LICENSE.txt COPYONLY)
  configure_file("${spirv_cross_SOURCE_DIR}/LICENSE" licenses/SPIRV-Cross-LICENSE.txt COPYONLY)
  foreach(name IN LISTS shader_libraries)
    target_link_libraries(rinkside_metal4 PRIVATE ${name})
    string(APPEND link_files "$<TARGET_FILE:${name}>\n")
  endforeach()
endif()
file(GENERATE OUTPUT shader-libraries.txt CONTENT "${link_files}")
