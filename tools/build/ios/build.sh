#!/bin/bash
# Compile-only iOS build: the codegen tool runs on the Mac, the game is
# cross-compiled for arm64-apple-ios and assembled into an unsigned .app.
set -euo pipefail
cd "$(dirname "$0")/../../.."
[[ $(uname -sm) == "Darwin arm64" ]] || { echo "Run on Apple Silicon." >&2; exit 1; }
sdk=${REXSDK_DIR:?Set REXSDK_DIR to the patched ReXGlue checkout}
metal=${METAL_TOOLS:?Set METAL_TOOLS to the Metal toolchain directory}
host=out/ios-host
build=out/ios-arm64
printf '%s  out/game/default.xex\n' d818eb15775c1fee34b057b0fc494b211535d07123230ee45bd7d40991c55624 | shasum -a 256 -c -
# The codegen tool is a macOS host program: configure the macOS target in its
# own folder and build only the codegen target, which writes generated/default.
cmake -S . -B "$host" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DREXSDK_DIR="$sdk" \
  -DREXGLUE_METAL_SHADER_CONVERTER_DIR="$metal/converter" \
  -DREXGLUE_DXC_INCLUDE_DIR="$metal/dxc" -DREXGLUE_DXILCONV_LIBRARY_DIR="$metal/lib" \
  -DRINKSIDE_SHADER_PRECOMPILE=ON
if [[ ! -f generated/default/sources.cmake ]]; then
    cmake --build "$host" --target nhllegacy_macos_codegen --parallel "${NHL_BUILD_JOBS:-6}"
    test -s generated/default/sources.cmake
fi
# iOS has no runtime shader conversion: compile the warmup shader set on this
# Mac into the metallib store the app opens read-only from its bundle.
cmake --build "$host" --target rinkside_shader_precompile --parallel "${NHL_BUILD_JOBS:-6}"
rm -rf out/metal-store
"$host/rinkside_shader_precompile" out/game/shaders out/metal-store
test -f out/metal-store/metal/454109EC/identity.manifest
# The ISO installer is the Rust builder as an aarch64-apple-ios static library
# (launcher/builder, C ABI in include/nhl_builder.h). CI builds it in the
# builder job and passes the artifact through RINKSIDE_IOS_BUILDER_LIB.
builder_lib=${RINKSIDE_IOS_BUILDER_LIB:-launcher/target/aarch64-apple-ios/release/libnhl_builder.a}
if [[ ! -f "$builder_lib" ]]; then
    (cd launcher && "${CARGO:-cargo}" build --locked --release -p nhl-legacy-builder --lib --target aarch64-apple-ios)
fi
test -f "$builder_lib"
lipo "$builder_lib" -verify_arch arm64
builder_lib="$(cd "$(dirname "$builder_lib")" && pwd)/$(basename "$builder_lib")"
# Cross-compile the runtime and the game for arm64-apple-ios. The SDK modules
# are static archives linked into the app; no dylibs are staged.
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DREXSDK_DIR="$sdk" \
  -DREXGLUE_METAL_SHADER_CONVERTER_DIR="$metal/converter" \
  -DREXGLUE_DXC_INCLUDE_DIR="$metal/dxc" \
  -DRINKSIDE_IOS_FRONTEND="${RINKSIDE_IOS_FRONTEND:-OFF}" \
  -DRINKSIDE_IOS_BUILDER_LIB="$builder_lib"
cmake --build "$build" --target nhllegacy --parallel "${NHL_BUILD_JOBS:-6}"
# Prove the binary targets iOS (LC_BUILD_VERSION platform 2), not macOS.
otool -l "$build/nhllegacy" | grep -A4 LC_BUILD_VERSION | grep -q "platform 2" ||
    { echo "nhllegacy is not an iOS binary" >&2; exit 1; }

if [[ ${RINKSIDE_IOS_PACKAGE:-1} != 0 ]]; then
    tools/build/ios/package.sh
fi
