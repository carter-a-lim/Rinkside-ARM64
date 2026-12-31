#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
[[ $(uname -sm) == "Darwin arm64" ]] || { echo "Run on Apple Silicon." >&2; exit 1; }
sdk=${REXSDK_DIR:?Set REXSDK_DIR to the patched ReXGlue checkout}
metal=${METAL_TOOLS:?Set METAL_TOOLS to the Metal toolchain directory}
build=out/macos
printf '%s  out/game/default.xex\n' d818eb15775c1fee34b057b0fc494b211535d07123230ee45bd7d40991c55624 | shasum -a 256 -c -
bash tools/build/macos/libusb.sh
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DREXSDK_DIR="$sdk" \
  -DREXGLUE_METAL_SHADER_CONVERTER_DIR="$metal/converter" \
  -DREXGLUE_DXC_INCLUDE_DIR="$metal/dxc" -DREXGLUE_DXILCONV_LIBRARY_DIR="$metal/lib"
# A first configure cannot see the generated translation units or registration
# table yet. Ninja only tracks sources.cmake once it exists.
if [[ ! -f generated/default/sources.cmake ]]; then
    cmake --build "$build" --target nhllegacy_macos_codegen --parallel "${NHL_BUILD_JOBS:-6}"
    test -s generated/default/sources.cmake
    cmake -S . -B "$build"
fi
cmake --build "$build" --target nhllegacy --parallel "${NHL_BUILD_JOBS:-6}"

METAL_TOOLS="$metal" tools/build/macos/package.sh

if [[ ${RINKSIDE_GAME_ONLY:-0} != 1 ]]; then
    bash launcher/build-macos.sh "$PWD/$build/RinkSide.app"
fi
