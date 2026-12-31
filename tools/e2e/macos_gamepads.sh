#!/bin/bash
# Check the actual packaged SDL and ReX input module, without starting the title.
set -euo pipefail
cd "$(dirname "$0")/../.."
sdk=${REXSDK_DIR:?Set REXSDK_DIR to the patched SDK}
out="$PWD/out/macos-gamepads"
mkdir -p "$out"
bin=$(cd "${1:-out/macos/RinkSide.app}/Contents/MacOS" && pwd)
unset DYLD_LIBRARY_PATH
otool -L "$bin/libSDL3.0.dylib" | grep -F '@rpath/libusb-1.0.0.dylib'
xcrun clang++ -std=c++23 -fexperimental-library -fno-char8_t \
  -Iout/macos/rexglue-sdk/include -I"$sdk" -I"$sdk/include" -I"$sdk/thirdparty" \
  -I"$sdk/thirdparty/sdl3/include" tools/e2e/macos_gamepads.cpp \
  "$bin/librexbase.dylib" "$bin/libSDL3.0.dylib" "$bin/librexhid-sdl3.dylib" \
  -Wl,-rpath,"$bin" -o "$out/check"
"$out/check" | tee "$out/results.txt"
