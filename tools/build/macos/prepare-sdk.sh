#!/bin/bash
# Prepare a dedicated checkout. Never reset or clean an existing SDK tree.
set -euo pipefail
cd "$(dirname "$0")/../../.."
sdk=${REXSDK_DIR:?Choose a directory for a dedicated ReXGlue SDK checkout}
revision=f5a34069d3f0daeb2c7fa5a075a1e0a361ede149
if [[ ! -e "$sdk" ]]; then
    git init "$sdk"
    git -C "$sdk" remote add origin https://github.com/rexglue/rexglue-sdk.git
    git -C "$sdk" fetch --depth 1 origin "$revision"
    git -C "$sdk" checkout --detach "$revision"
fi
if [[ $(git -C "$sdk" rev-parse HEAD) != "$revision" ]]; then
    echo "Expected the Metal SDK at $revision. Choose a new REXSDK_DIR." >&2
    exit 1
fi
git -C "$sdk" submodule update --init --recursive --depth 1 --jobs 6
# These incremental patches extend functions added by the base Metal patch.
# Include only installed overlays when checking an older SDK checkout.
check_metal_stack() {
    local extra
    local patches=("$PWD/tools/sdk/rexglue-metal.patch")
    for extra in "$PWD"/tools/sdk/rexglue-metal-{frames,replay,sync,registers,audio}.patch; do
        if git -C "$sdk" apply --reverse --check "$extra" 2>/dev/null; then
            patches+=("$extra")
        fi
    done
    cat "${patches[@]}" | git -C "$sdk" apply --reverse --check -
}

for patch in rexglue-metal rexglue-readonly-overlays rexglue-metal-netplay rexglue-metal-xma rexglue-metal-profile rexglue-metal-display rexglue-metal-shader-reuse rexglue-metal-warmup rexglue-metal-frames rexglue-metal-replay rexglue-metal-sync rexglue-metal-tail rexglue-metal-draw rexglue-metal-registers rexglue-metal-officials rexglue-metal-audio rexglue-metal-gamepads rexglue-metal-latency; do
    file="$PWD/tools/sdk/$patch.patch"
    if git -C "$sdk" apply --check "$file" 2>/dev/null; then
        git -C "$sdk" apply "$file"
    elif [[ $patch == rexglue-metal ]]; then
        check_metal_stack
    elif [[ $patch == rexglue-metal-latency || $patch == rexglue-metal-display ]] &&
         ! git -C "$sdk" apply --reverse --check "$file" 2>/dev/null; then
        # Upgrade existing presenter patches without resetting the SDK checkout.
        upgrade="$PWD/tools/sdk/$patch-upgrade.patch"
        if [[ $patch == rexglue-metal-latency ]]; then
            # Older trees may still have the original 60 FPS-only patch.
            if git -C "$sdk" apply --check "$upgrade" 2>/dev/null; then
                git -C "$sdk" apply "$upgrade"
            fi
            upgrade="$PWD/tools/sdk/$patch-vsync.patch"
        fi
        git -C "$sdk" apply "$upgrade"
        git -C "$sdk" apply --reverse --check "$file"
    else
        git -C "$sdk" apply --reverse --check "$file"
    fi
done
