#!/bin/bash
# Build and exercise native Metal 4 offscreen using local game shaders.
set -euo pipefail
cd "$(dirname "$0")/../.."
build="${RINKSIDE_METAL4_BUILD:-$PWD/out/metal4}"
shaders="${1:-$PWD/out/game/_compiled/shaders}"
if [[ ! -d "$shaders" ]]; then
    echo "Missing game shader directory: $shaders" >&2
    exit 1
fi

prefix="${RINKSIDE_METAL4_PREFIX:-}"
if [[ -n "$prefix" ]]; then
    export DYLD_LIBRARY_PATH="$prefix/lib${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
fi
cmake -S shared/renderer/direct/metal4 -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DRINKSIDE_METAL4_PREFIX="$prefix"
cmake --build "$build" --target metal4_check --parallel "${NHL_BUILD_JOBS:-6}"
otool -L "$build/metal4_check" > "$build/linked.txt"
if grep -Ei 'libvulkan|moltenvk' "$build/linked.txt"; then
    echo "Unexpected Vulkan dependency in Metal 4 build" >&2
    exit 1
fi
MTL_DEBUG_LAYER=1 "$build/metal4_check" "$shaders" 2>&1 | tee "$build/validation.log"
