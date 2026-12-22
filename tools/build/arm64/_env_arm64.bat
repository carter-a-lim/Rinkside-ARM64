@echo off
REM Shared build environment for the native Windows ARM64 build (tools\build\arm64).
REM Mirrors tools\build\_env.bat but targets win-arm64: vcvarsarm64, -march=armv8-a,
REM win-arm64-ffx build/install dirs, and the ARM64 Vulkan SDK.

for %%i in ("%~dp0..\..\..") do set "REPO_ROOT=%%~fi"
if not defined REXGLUE_SDK_SRC set "REXGLUE_SDK_SRC=%REPO_ROOT%\third_party\rexglue-sdk"
set "REXGLUE_SDK_BUILD=%REXGLUE_SDK_SRC%\out\build\win-arm64-ffx"
set "REXGLUE_SDK_INSTALL=%REXGLUE_SDK_SRC%\out\install\win-arm64-ffx"

REM Vulkan SDK (ARM64): honor VULKAN_SDK, else newest under the user SDK dir or C:\VulkanSDK.
if not defined VULKAN_SDK (
  for /d %%v in ("%USERPROFILE%\VulkanSDK\*") do set "VULKAN_SDK=%%~fv"
)
if not defined VULKAN_SDK (
  for /d %%v in ("C:\VulkanSDK\*") do set "VULKAN_SDK=%%~fv"
)
if not defined VULKAN_SDK (
  echo [env] ERROR: Vulkan SDK not found ^(install LunarG Vulkan SDK for Windows ARM64 or set VULKAN_SDK^)
  exit /b 1
)

REM MSVC ARM64 environment.
if not defined VCVARSARM64 (
  for %%e in (BuildTools Community Professional Enterprise) do (
    if not defined VCVARSARM64 if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvarsarm64.bat" set "VCVARSARM64=C:\Program Files (x86)\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvarsarm64.bat"
    if not defined VCVARSARM64 if exist "C:\Program Files\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvarsarm64.bat" set "VCVARSARM64=C:\Program Files\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvarsarm64.bat"
  )
)
if not defined VCVARSARM64 (
  echo [env] ERROR: Visual Studio 2022 vcvarsarm64.bat not found ^(install VS2022 with the C++ ARM64 workload, or set VCVARSARM64^)
  exit /b 1
)
call "%VCVARSARM64%" >nul
if errorlevel 1 exit /b 1

REM Prefer standalone LLVM (clang 22+); it targets aarch64-pc-windows-msvc on this host.
if exist "C:\Program Files\LLVM\bin\clang.exe" set "PATH=C:\Program Files\LLVM\bin;%PATH%"
set "PATH=%VULKAN_SDK%\Bin;%PATH%"

if not defined RINKSIDE_CACHE_DIR set "RINKSIDE_CACHE_DIR=%LOCALAPPDATA%\rinkside-build-cache-arm64"
set "CCACHE_ARGS="
for /f "delims=" %%c in ('where ccache 2^>nul') do if not defined CCACHE_ARGS set "CCACHE_ARGS=%%c;cache_dir=%RINKSIDE_CACHE_DIR%\ccache;max_size=20G;depend_mode=true;sloppiness=pch_defines,time_macros"
if defined CCACHE_ARGS set "CCACHE_ARGS=-DCMAKE_C_COMPILER_LAUNCHER="%CCACHE_ARGS%" -DCMAKE_CXX_COMPILER_LAUNCHER="%CCACHE_ARGS%""
set "GIT_CONFIG_COUNT=0"
call :git_mirror glslang https://github.com/KhronosGroup/glslang.git
call :git_mirror dxc-bin https://github.com/renderbag/dxc-bin.git
set "THINLTO_LINK_FLAGS=-Xlinker /lldltocache:%RINKSIDE_CACHE_DIR%\thinlto -Xlinker /lldltocachepolicy:cache_size_bytes=10g -Xlinker /opt:lldltojobs=all"
exit /b 0

:git_mirror
set "_mirror=%RINKSIDE_CACHE_DIR%\git\%1.git"
if not exist "%_mirror%\HEAD" git clone -q --mirror %2 "%_mirror%"
if not exist "%_mirror%\HEAD" exit /b 0
set "GIT_CONFIG_KEY_%GIT_CONFIG_COUNT%=url.%_mirror:\=/%%.insteadOf"
set "GIT_CONFIG_VALUE_%GIT_CONFIG_COUNT%=%2"
set /a GIT_CONFIG_COUNT+=1
exit /b 0
