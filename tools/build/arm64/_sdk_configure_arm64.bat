@echo off
REM Configure the ReXGlue SDK for native Windows ARM64 (win-arm64-ffx).
REM Same options as tools\build\_ffx_sdk_configure.bat with -march=armv8-a and
REM FidelityFX disabled: the pinned FidelityFX SDK's ffx-api CMake only supports
REM VK_X64 (no VK_ARM64), so there is no ARM64 amd_fidelityfx_vk.dll to import.
REM The game guards all FidelityFX use with REX_HAS_FIDELITYFX_SDK.
call "%~dp0_env_arm64.bat" || exit /b 1
set "BLD=%REXGLUE_SDK_BUILD%"
if exist "%BLD%\CMakeCache.txt" (
  findstr /b /c:"CMAKE_GENERATOR_PLATFORM:" "%BLD%\CMakeCache.txt" >nul && (
    del /q "%BLD%\CMakeCache.txt"
    if exist "%BLD%\CMakeFiles" rmdir /s /q "%BLD%\CMakeFiles"
  )
)
cmake -S "%REXGLUE_SDK_SRC%" -B "%BLD%" ^
  -G "Ninja Multi-Config" ^
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ ^
  "-DCMAKE_C_FLAGS=-march=armv8-a -flto=thin" "-DCMAKE_CXX_FLAGS=-march=armv8-a -flto=thin" ^
  "-DCMAKE_SHARED_LINKER_FLAGS=-flto=thin -fuse-ld=lld" ^
  "-DCMAKE_EXE_LINKER_FLAGS=-flto=thin -fuse-ld=lld" ^
  -DCMAKE_CXX_STANDARD=23 ^
  "-DCMAKE_CONFIGURATION_TYPES=Debug;Release;RelWithDebInfo" ^
  "-DCMAKE_CROSS_CONFIGS=all" "-DCMAKE_DEFAULT_CONFIGS=all" -DCMAKE_DEFAULT_BUILD_TYPE=Release ^
  "-DCMAKE_INSTALL_PREFIX=%REXGLUE_SDK_INSTALL%" ^
  -DREXGLUE_USE_D3D12=ON -DREXGLUE_USE_VULKAN=ON ^
  -DREXGLUE_ENABLE_FIDELITYFX=OFF ^
  -DREXGLUE_ENABLE_TRACY=OFF -DREXGLUE_ENABLE_PERF_COUNTERS=OFF
if errorlevel 1 (echo CONFIGURE_EXIT=1) else (echo CONFIGURE_EXIT=0)
