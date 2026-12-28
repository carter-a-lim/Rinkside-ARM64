# Fetch + pin + patch the ReXGlue SDK this port builds against, and fetch the
# vendored third-party deps (plume / XenosRecomp). Idempotent - re-run to repair.
#
# The SDK is public (https://github.com/rexglue/rexglue-sdk, BSD-3). This project
# pins the exact commit the port was developed against and applies the title-
# specific patch (tools/sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch): Vulkan texture/
# translator fixes (signed BC5 normals, cube sanitizer, exp_adjust), the
# NHL_VK_READBACK_MODE perf override, and the prebuilt-FidelityFX import path.
#
# Usage:  pwsh tools/build/setup_sdk.ps1   (or powershell -File tools/build/setup_sdk.ps1)
#   -SdkDir <path>   where to put the SDK source (default third_party/rexglue-sdk)
param(
    [string]$SdkDir = "",
    [string]$Pin = "bd9b51918faa71f962fa38af6d5f744af9aba2ce"
)
$ErrorActionPreference = "Stop"

$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not $SdkDir) { $SdkDir = Join-Path $repo "third_party\rexglue-sdk" }
$patch = Join-Path $repo "tools\sdk\rexglue-vulkan-nhl-legacy-bd9b519.patch"

# 1. Clone / pin the SDK.
if (-not (Test-Path (Join-Path $SdkDir ".git"))) {
    Write-Host "[sdk] cloning rexglue-sdk -> $SdkDir"
    git clone --recursive https://github.com/rexglue/rexglue-sdk $SdkDir
    if ($LASTEXITCODE -ne 0) { throw "git clone failed" }
}
Write-Host "[sdk] pinning $Pin"
# The pin is not reachable from any branch tip of the public repo, so a plain
# clone doesn't contain it; fetch it explicitly by SHA (no-op once present).
# (rev-parse -q is silent when it's missing: a redirected native stderr line
# under Stop is a terminating error in Windows PowerShell 5.1.)
git -C $SdkDir rev-parse -q --verify "$Pin^{commit}" | Out-Null
if ($LASTEXITCODE -ne 0) {
    git -C $SdkDir fetch origin $Pin
    if ($LASTEXITCODE -ne 0) { throw "git fetch $Pin failed" }
}
git -C $SdkDir checkout $Pin
if ($LASTEXITCODE -ne 0) { throw "git checkout $Pin failed" }
git -C $SdkDir submodule update --init --recursive
if ($LASTEXITCODE -ne 0) { throw "git submodule update failed" }

# 2. Apply the pinned patches (skip each if already applied).
#    - the title patch (Vulkan/texture/readback fixes)
#    - upstream codegen cherry-picks that postdate the pin (e.g. the conditional
#      bcctr tail-recovery fix, upstream 10cf1ad - a conditional bnectr/beqctr
#      used to end the block and silently drop the rest of the function)
#    - the netplay clock hook (Clock::set_guest_tick_source, online/client/netplay/netplay.cpp)
#    - the guest vblank rate cvar (frame-rate cap, shared/performance/frame_pacing.cpp)
#    - Vulkan perf: no unread "some"-mode resolve copies, optional async
#      occlusion queries, Vulkan-on-D3D12 devices ranked last, and the
#      NHL_VK_GPU_PROFILE per-draw GPU timings
#    - a high-resolution timer for the guest vblank thread (even frame pacing
#      at high frame-rate caps; applies on top of the vblank rate patch)
#    - background Vulkan submission: command-buffer replay and vkQueueSubmit on
#      a worker thread, in order (REX_VK_ASYNC_SUBMIT=0 disables)
#    - command processor CPU: bulk register-range writes, unchanged-constant
#      skip on the bulk path, no per-draw vector allocation in RequestRanges,
#      and a sleeping (not spinning) timer-queue thread
#    - Vulkan texture descriptor sets kept for draws with unchanged bindings
#    - REX_CP_WAIT_STATS=1: log what WAIT_REG_MEM packets wait on
#    - RequestEarlyGuestVblank (uncapped: flip right away, shared/performance/frame_pacing.cpp)
#    - vulkan_prefer_present_mode_mailbox: mailbox where offered, else immediate
#    - no EDRAM copies into render targets a clear rectangle fully overwrites
#      (skip_transfers_into_full_overwrites); NHL_VK_RT_TRACE logs the draws
#    - display modes: exclusive fullscreen (VK_EXT_full_screen_exclusive,
#      rex::ui::vulkan::SetFullscreenExclusive) and the keyboard/mouse driver
#      giving back the app's cursor visibility (auto-hide) when it lets go
#    - REX_VK_PIPELINE_LOG=1: command-thread time of new shaders and pipelines,
#      and presents skipped while a pipeline compiles
#    - cached vertex buffers rechecked after CPU writes (the draw path skipped
#      buffers with an unchanged fetch constant and drew stale vertices)
#    - REX_SHMEM_STATS=1: per-frame guest memory uploads, write-protection
#      calls, invalidations and render passes ended
#    - REX_VK_HOIST_UPLOADS=1 (opt-in): guest memory uploads go into a slot
#      before the render pass instead of ending it
#    - write protection re-armed only for pages that become valid (resolved
#      ranges that were already valid stay watched)
#    - host render targets without VK_EXT_shader_stencil_export (NVIDIA):
#      depth -> stencil bit transfers test the source stencil instead of
#      writing every bit (the scoreboard's masked panels showed through)
#    - ImGuiDrawer::immediate_drawer(): textures for overlay images made while the
#      game runs (players' pictures in lobbies, online/client/lobby/lobby_pictures.h)
#    - faster codegen, same output: no all-pairs scans when functions are added
#      or GapFill cleans up; unchanged generated files keep their timestamps
#      (documentation/workflows/build-speed-codegen.md)
#    - upstream XMA decoder fixes (loop wraps, recycled contexts, inline decode)
#    - XMA output ring: output_buffer_valid cleared only when a pass fills the ring
#      (titles read equal offsets + !valid as FULL and replayed the whole stale
#      ring: the robotic/buzzy gameplay and menu sound effects)
#    - exclusive fullscreen alt-tab crash: only ask for exclusive mode while the
#      window is in front, release it before the swapchain is retired, and never
#      present with a refused exclusive swapchain (it lost the device)
#    - mfmsr reads the thread's own global-lock depth instead of taking the
#      lock, so every lwarx/stwcx. free-list operation locks once, not twice
#      (documentation/archive/perf-cpu-notes.md; rerun codegen after applying)
#    - the timer thread sleeps the last 1.5 ms before a deadline on a
#      high-resolution timer instead of spinning (the 1 ms KeTimeStampBundle
#      timer kept it at a full core)
#    - alt-tab/minimize crash while loading: the SDL input driver defers its
#      event pump instead of running it inside a UI drawer (it dispatched WM_SIZE
#      mid-paint; the presenter side is rexglue-presenter-resize-during-paint)
#    - readback_resolve_ignore_size_gate: the title reads back a resolve over the
#      NHL_VK_READBACK_MAX_LEN gate while a texture composite is in flight (1024x1024
#      composites, EASHL club jerseys, are 4 MB: shared/media/composite_readback.cpp)
#    - 1080p render: a 1.5x draw resolution scale (cvar draw_resolution_scale_1_5x,
#      fragment shader interlock path only); its shaders are step 2b
#    - cheaper render target passes, same pixels, by default on Intel integrated
#      GPUs only (cheaper_render_target_passes = auto, on, off): clears instead of copies of a
#      just-cleared depth buffer (forward_constant_depth_clears), rectangle draws
#      claim only the rows they touch (claim_only_rectangle_rows), resolves without
#      the EDRAM buffer in between (direct_host_resolve; shaders: step 2b)
#    - Windows ARM64 (win-arm64): ARM64 exception-handler context copy/writeback
#      and the <windows.h> include order in xex_module.cpp; DrainSubmissions()
#      before a blocking vkWaitForFences (the Adreno driver hangs on a fence
#      whose vkQueueSubmit has not run yet); the swapchain_format assignment
#      that stops the guest output paint pipeline being recreated every paint;
#      the presenter UI-tick notify; the high guard page read-only for guest
#      stack walkers; NHL_PERF_TRACE=1 [vk-paint]/[vk-cp] timing lines
#    - x64: guest threads are not tied to one CPU each (the ARM64 patch does that)
$patches = @($patch, (Join-Path $repo "tools\sdk\rexglue-codegen-bcctr-tail-fix.patch"),
             (Join-Path $repo "tools\sdk\rexglue-netplay-clock.patch"),
             (Join-Path $repo "tools\sdk\rexglue-guest-vblank-rate.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vulkan-perf.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vblank-precise-timer.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-async-submit.patch"),
             (Join-Path $repo "tools\sdk\rexglue-cp-cpu-round2.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-texture-descriptor-reuse.patch"),
             (Join-Path $repo "tools\sdk\rexglue-cp-wait-stats.patch"),
             (Join-Path $repo "tools\sdk\rexglue-early-vblank.patch"),
             (Join-Path $repo "tools\sdk\rexglue-present-prefer-mailbox.patch"),
             (Join-Path $repo "tools\sdk\rexglue-rt-skip-overwritten-transfers.patch"),
             (Join-Path $repo "tools\sdk\rexglue-display-modes.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-pipeline-log.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-vertex-buffer-recheck.patch"),
             (Join-Path $repo "tools\sdk\rexglue-shmem-stats.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-hoist-uploads.patch"),
             (Join-Path $repo "tools\sdk\rexglue-protect-new-pages-only.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-stencil-bit-transfer.patch"),
             (Join-Path $repo "tools\sdk\rexglue-imgui-texture-access.patch"),
             (Join-Path $repo "tools\sdk\rexglue-codegen-parallel.patch"),
             (Join-Path $repo "tools\sdk\rexglue-xma-decoder-fixes.patch"),
             (Join-Path $repo "tools\sdk\rexglue-xma-output-valid.patch"),
             (Join-Path $repo "tools\sdk\rexglue-fullscreen-exclusive-alttab.patch"),
             (Join-Path $repo "tools\sdk\rexglue-global-lock-depth.patch"),
             (Join-Path $repo "tools\sdk\rexglue-timer-queue-hires.patch"),
             (Join-Path $repo "tools\sdk\rexglue-presenter-resize-during-paint.patch"),
             (Join-Path $repo "tools\sdk\rexglue-audio-device-fallback.patch"),
             (Join-Path $repo "tools\sdk\rexglue-no-resize-mid-paint.patch"),
             (Join-Path $repo "tools\sdk\rexglue-xma-zero-output-buffer.patch"),
             (Join-Path $repo "tools\sdk\rexglue-intel-no-dynamic-rendering.patch"),
             (Join-Path $repo "tools\sdk\rexglue-sdl-gamepads-on-ui-thread.patch"),
             (Join-Path $repo "tools\sdk\rexglue-composite-size-gate.patch"),
             (Join-Path $repo "tools\sdk\rexglue-sdl-player-one-slot.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-resolution-scale-1-5x.patch"),
             (Join-Path $repo "tools\sdk\rexglue-rosetta-vdswap-scalar-zero.patch"),
             (Join-Path $repo "tools\sdk\rexglue-rt-cheaper-passes.patch"),
             (Join-Path $repo "tools\sdk\rexglue-arm64.patch"),
             (Join-Path $repo "tools\sdk\rexglue-x64-free-threads.patch"),
             (Join-Path $repo "tools\sdk\rexglue-exclusive-only-if-allowed.patch"),
             (Join-Path $repo "tools\sdk\rexglue-vk-texture-table.patch"),
             (Join-Path $repo "tools\sdk\rexglue-new-frame-wakes-window.patch"))
# The patches stack on the same files, so they can't be checked one by one
# against a partly patched tree. Build the patched tree in a scratch index (the
# real index stays at the pin) and write only the files that differ from it: a
# top-up rewrites just what changed, and the SDK rebuild stays incremental.
$env:GIT_INDEX_FILE = Join-Path ([IO.Path]::GetTempPath()) "setup_sdk-$PID.index"
try {
    git -C $SdkDir read-tree $Pin
    if ($LASTEXITCODE -ne 0) { throw "git read-tree $Pin failed" }
    # Each step's tree, to tell a partly patched file from a local edit.
    $trees = @(git -C $SdkDir write-tree)
    foreach ($p in $patches) {
        git -C $SdkDir apply --cached --ignore-whitespace $p
        if ($LASTEXITCODE -ne 0) { throw "[sdk] $(Split-Path -Leaf $p) does not apply to $Pin plus the patches listed before it." }
        $trees += git -C $SdkDir write-tree
    }
    git -C $SdkDir update-index -q --refresh 2>$null | Out-Null  # nonzero when files differ
    # The whole tree, not just the files today's patches touch: a file a removed
    # patch changed must be restored or reported too.
    $stale = @(git -C $SdkDir diff-files --name-only --ignore-submodules)
    # Patches never reach inside submodules (libmspack and o1heap are dirty from
    # step 3's symlinks), so other local changes there are only reported.
    $dirtySubs = @(git -C $SdkDir diff-files --name-only --ignore-submodules=untracked |
                   Where-Object { $stale -notcontains $_ -and $_ -notin @("thirdparty/libmspack", "thirdparty/o1heap") })
    if ($dirtySubs.Count) {
        Write-Warning "[sdk] submodules with local changes that are not from the patches: $($dirtySubs -join ', ')"
    }
    if ($stale.Count -eq 0) {
        Write-Host "[sdk] all $($patches.Count) patches already applied - OK"
    } else {
        # Only overwrite files that hold the pin's or some patch step's content.
        # (git diff, not hash-object: under autocrlf a CRLF patch checkout adds
        # CRLF lines, and only a comparison against the patched index keeps them.)
        $edited = @($stale | Where-Object { Test-Path -LiteralPath (Join-Path $SdkDir $_) })
        foreach ($t in $trees) {
            if ($edited.Count -eq 0) { break }
            $differ = @(git -C $SdkDir diff --name-only $t -- $edited)
            $edited = @($edited | Where-Object { $differ -contains $_ })
        }
        if ($edited.Count) {
            throw "[sdk] these files have changes that are not from the patches:`n  $($edited -join "`n  ")`nKeep them elsewhere, or discard them with: git -C `"$SdkDir`" checkout -- <file> ; then re-run."
        }
        git -C $SdkDir checkout-index -f -- $stale
        if ($LASTEXITCODE -ne 0) { throw "git checkout-index failed" }
        $stale | ForEach-Object { Write-Host "[sdk] patched $_" }
    }
} finally {
    Remove-Item -ErrorAction SilentlyContinue $env:GIT_INDEX_FILE
    Remove-Item Env:GIT_INDEX_FILE
}

# 2b. The 1.5x patch's precompiled shaders (tools/sdk/shaders-1_5x/build.ps1 builds them
#     from tools/sdk/shaders-1_5x/src). Untracked in the SDK tree, so copied, not patched.
$spirvDir = Join-Path $SdkDir "src\graphics\shaders\vulkan_spirv"
foreach ($h in Get-ChildItem (Join-Path $repo "tools\sdk\shaders-1_5x\generated") -Filter "*.h") {
    $dest = Join-Path $spirvDir $h.Name
    if (-not (Test-Path $dest) -or (Get-FileHash $dest).Hash -ne (Get-FileHash $h.FullName).Hash) {
        Copy-Item -Force $h.FullName $dest
        Write-Host "[sdk] shader $($h.Name)"
    }
}

# 2c. Patches to the SDK's SDL3 submodule (thirdparty/sdl3), applied inside it: the scratch
#     index above can't see submodule files. Each is skipped when it is already applied.
#     sdl3-audio-device-fixes: upstream audio fixes for device disconnect / default migration
#     (prod crash on SDL's playback thread after an output device went away).
$sdlDir = Join-Path $SdkDir "thirdparty\sdl3"
foreach ($p in @((Join-Path $repo "tools\sdk\sdl3-audio-device-fixes.patch"))) {
    git -C $sdlDir apply --reverse --check --ignore-whitespace $p 2>$null
    if ($LASTEXITCODE -eq 0) { Write-Host "[sdk] SDL3: $(Split-Path -Leaf $p) already applied - OK"; continue }
    git -C $sdlDir apply --ignore-whitespace $p
    if ($LASTEXITCODE -ne 0) { throw "[sdk] $(Split-Path -Leaf $p) does not apply to thirdparty\sdl3" }
    Write-Host "[sdk] SDL3: applied $(Split-Path -Leaf $p)"
}

# 3. Materialize git symlinks that Windows git checks out as plain text files.
#    libmspack's cabextract/mspack/*.{c,h} are symlinks to ../../libmspack/mspack;
#    without this the SDK build fails compiling "files" that contain only a path
#    (this is also what the original dev tree's unexplained submodule "-dirty"
#    state was). Idempotent: already-materialized files have no 120000 ls-files
#    entry content mismatch worth guarding - we just rewrite from the target.
foreach ($sub in @("thirdparty\libmspack", "thirdparty\o1heap")) {
    $subPath = Join-Path $SdkDir $sub
    $links = git -C $subPath ls-files -s | Where-Object { $_ -match '^120000' } |
             ForEach-Object { ($_ -split "`t")[1] }
    foreach ($rel in $links) {
        $file = Join-Path $subPath $rel
        $content = (Get-Content -Raw $file -ErrorAction SilentlyContinue)
        if ($null -eq $content -or $content.Length -gt 260 -or $content -match "`n.*`n") { continue }  # already materialized
        $target = Join-Path (Split-Path -Parent $file) $content.Trim()
        if (Test-Path $target) {
            Copy-Item -Force $target $file
            Write-Host "[sdk] materialized symlink $sub\$rel"
        }
    }
}

# 4. Vendored high-cut deps (required unconditionally by CMakeLists for now).
& (Join-Path $repo "tools\build\fetch_thirdparty.ps1")

Write-Host ""
Write-Host "SDK ready at $SdkDir (commit $Pin + title patch)."
Write-Host "Next: tools\build\_ffx_sdk_configure.bat  (see documentation/bootstrap.md for the full order)"
