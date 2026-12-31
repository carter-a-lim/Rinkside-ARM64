#!/bin/bash
# Test the patched Mac mixer at device boundaries without opening a speaker.
set -euo pipefail
cd "$(dirname "$0")/../.."
sdk=${REXSDK_DIR:?Set REXSDK_DIR to the patched SDK}
out="$PWD/out/macos-audio"
mkdir -p "$out"
lib="$sdk/out/mac-arm64"
xcrun clang++ -std=c++23 -fexperimental-library -O3 -ffp-model=strict -fno-char8_t \
  -DREX_BUILDING_APU -Iout/macos/rexglue-sdk/include -I"$sdk" -I"$sdk/include" -I"$sdk/src" -I"$sdk/thirdparty" \
  tools/e2e/macos_audio.cpp "$sdk/src/apu/audio_system.cpp" "$sdk/src/apu/mix.cpp" \
  -L"$lib" -lrexbase -Wl,-rpath,"$lib" -o "$out/check"
"$out/check" | tee "$out/results.txt"
