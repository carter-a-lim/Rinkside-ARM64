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
# Recognise a checkout prepared from this exact patch set without re-checking
# each patch: a later patch may edit lines an earlier one added.
stamp=$(cat "$PWD"/tools/sdk/*.patch "$PWD/tools/build/macos/prepare-sdk.sh" | git hash-object --stdin)
if [[ -f "$sdk/.rexglue-patches" && "$(cat "$sdk/.rexglue-patches")" == "$stamp" ]]; then
    exit 0
fi
# These incremental patches extend functions added by the base Metal patch.
# Include only installed overlays when checking an older SDK checkout.
check_metal_stack() {
    local extra
    local patches=("$PWD/tools/sdk/rexglue-metal.patch")
    for extra in "$PWD"/tools/sdk/rexglue-metal-{frames,replay,sync,registers}.patch; do
        if git -C "$sdk" apply --reverse --check "$extra" 2>/dev/null; then
            patches+=("$extra")
        fi
    done
    cat "${patches[@]}" | git -C "$sdk" apply --reverse --check -
}

for patch in rexglue-metal rexglue-readonly-overlays rexglue-metal-netplay rexglue-metal-xma rexglue-metal-profile rexglue-metal-display rexglue-metal-shader-reuse rexglue-metal-warmup rexglue-metal-frames rexglue-metal-replay rexglue-metal-sync rexglue-metal-tail rexglue-metal-draw rexglue-metal-registers rexglue-metal-officials rexglue-ios rexglue-ios-m2 rexglue-ios-math rexglue-ios-gpu-setup-log rexglue-ios-pipeline-init rexglue-ios-kernel-import rexglue-ios-dxt-decode rexglue-ios-async-pipeline rexglue-metal-column-split-depth-clear rexglue-metal-encoder-timing rexglue-metal-column-clear-diag rexglue-metal-column-clear-lookup rexglue-metal-direct-resolve-fallback rexglue-metal-shader-capture rexglue-ios-thread-qos rexglue-metal-draw-register-prefix rexglue-metal-bind-memo-miss-reasons rexglue-metal-vs-translate-descriptor-capture rexglue-metal-bind-memo-slot-counter rexglue-metal-strip-probe; do
    file="$PWD/tools/sdk/$patch.patch"
    if git -C "$sdk" apply --check "$file" 2>/dev/null; then
        git -C "$sdk" apply "$file"
    elif [[ $patch == rexglue-metal ]]; then
        check_metal_stack
    else
        git -C "$sdk" apply --reverse --check "$file"
    fi
done
echo "$stamp" > "$sdk/.rexglue-patches"
