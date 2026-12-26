@echo off
REM Build and install the ReXGlue SDK for native Windows ARM64.
REM "_sdk_build_install_arm64.bat Release" builds only Release (all the opt game links).
call "%~dp0_env_arm64.bat" || exit /b 1
set "BLD=%REXGLUE_SDK_BUILD%"
cmake --build "%BLD%" --config Release
if errorlevel 1 exit /b 1
cmake --install "%BLD%" --config Release
if errorlevel 1 exit /b 1
if /i "%~1"=="Release" exit /b 0
cmake --build "%BLD%" --config RelWithDebInfo
if errorlevel 1 exit /b 1
cmake --install "%BLD%" --config RelWithDebInfo
