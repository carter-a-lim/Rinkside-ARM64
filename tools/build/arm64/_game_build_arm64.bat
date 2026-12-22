@echo off
REM Optimized native Windows ARM64 build of nhllegacy.exe (win-arm64-vk-opt).
REM Mirrors tools\build\_build_vk_opt.bat with -march=armv8-a and the win-arm64-ffx
REM SDK install. Builds in place (no build view junction).
call "%~dp0_env_arm64.bat" || exit /b 1
set "VKSDK=%REXGLUE_SDK_INSTALL%"
set "BDIR=%REPO_ROOT%/out/build/win-arm64-vk-opt"
set "RX2FFI_ARG="
if defined RX2FFI_LIB set RX2FFI_ARG="-DRX2FFI_LIB=%RX2FFI_LIB%"
if not defined RX2FFI_REQUIRE set "RX2FFI_REQUIRE=OFF"
if "%1"=="configure" (
  cmake -S "%REPO_ROOT%" -B "%BDIR%" -G Ninja ^
    -DCMAKE_BUILD_TYPE=Release ^
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ ^
    -DCMAKE_C_FLAGS_RELEASE="-O3 -DNDEBUG -march=armv8-a -flto=thin" ^
    -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -march=armv8-a -flto=thin" ^
    -DCMAKE_EXE_LINKER_FLAGS="-flto=thin -fuse-ld=lld %THINLTO_LINK_FLAGS%" ^
    %CCACHE_ARGS% ^
    %RX2FFI_ARG% -DNHLLEGACY_REQUIRE_RX2FFI=%RX2FFI_REQUIRE% ^
    -DCMAKE_PREFIX_PATH=%VKSDK% ^
    -DNHLLEGACY_VULKAN_BACKEND=ON ^
    -DNHLLEGACY_BUILD_TRACE_TOOLS=OFF
  if errorlevel 1 (echo CONFIGURE_EXIT=1) else (echo CONFIGURE_EXIT=0)
) else (
  cmake --build "%BDIR%" --target nhllegacy
  if errorlevel 1 (echo BUILD_EXIT=1) else (echo BUILD_EXIT=0)
)
