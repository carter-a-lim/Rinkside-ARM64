# Builds and publishes the Windows ARM64 release (the shared self-hosted release runner
# runs this from .github/workflows/release.yml, after the launcher tests and the
# offline update rehearsal; it also works by hand):
#   1. links the build inputs git does not hold (generated\ recompiled code,
#      third_party\ SDK build) from the ARM64 development tree,
#   2. builds the optimized ARM64 game (out\build\win-arm64-vk-opt) and cross-compiles
#      the ARM64 Rust launcher (launcher\target\aarch64-pc-windows-msvc\release),
#   3. checks the game, runtime and launcher programs are ARM64 (PE machine 0xAA64),
#   4. packages the ARM64 release (package_online.ps1 -Arm64), publishes it to the
#      ARM64 update channel (/updates/arm64) and puts the zip and setup on the server.
#
#   powershell -ExecutionPolicy Bypass -File tools\release\release_arm64.ps1 -Version 0.36.5
#     -NoPublish  package only (no server upload)
#     -NoBuild    package the existing build outputs (out\build\win-arm64-vk-opt,
#                 launcher\target\aarch64-pc-windows-msvc\release) without rebuilding them
# Settings (environment, e.g. the runner's .env file):
#   NHL_DEV_TREE_ARM64 the ARM64 development checkout holding generated\ and third_party\
#                     (third_party\rexglue-sdk built and installed for ARM64:
#                     out\build\win-arm64-ffx, out\install\win-arm64-ffx)
#                     falls back to NHL_DEV_TREE when unset
#   NHL_BASE_PAYLOAD  an earlier release's payload\ (extractor, ffmpeg, tunables schema)
#   NHL_SERVER_URL    the server players use (https://<server>; required)
#   NHL_PROD_SSH      the server's SSH target for publishing (user@host; publish_update.ps1)
#   NHL_PROD_KEY      its SSH key file (optional: none = the SSH config's)
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [switch]$NoPublish,
    [switch]$NoBuild
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $repo
$dev = if ($env:NHL_DEV_TREE_ARM64) { $env:NHL_DEV_TREE_ARM64 } else { $env:NHL_DEV_TREE }
$base = $env:NHL_BASE_PAYLOAD
$server = $env:NHL_SERVER_URL
if (-not $server) { throw "NHL_SERVER_URL must name the server players use (https://<server>)" }
if (-not $NoPublish -and -not $env:NHL_PROD_SSH) { throw "NHL_PROD_SSH must name the server's SSH target (user@host) to publish" }
if (-not $dev -or -not (Test-Path "$dev\generated")) { throw "NHL_DEV_TREE_ARM64 (or NHL_DEV_TREE) must point at an ARM64 checkout with generated\ and third_party\" }
if (-not (Test-Path "$dev\third_party\rexglue-sdk\out\install\win-arm64-ffx\bin\rexruntime.dll")) {
    throw "the ARM64 dev tree has no ARM64 SDK install at third_party\rexglue-sdk\out\install\win-arm64-ffx (run tools\build\arm64\_sdk_build_install_arm64.bat Release there)"
}
if (-not $base -or -not (Test-Path "$base\manifest.toml")) { throw "NHL_BASE_PAYLOAD must point at a release payload\ folder" }
if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "version must look like 0.8.6" }

function Step($name) { Write-Host "`n=== $name ===" }

Step "Link build inputs from $dev"
foreach ($d in "generated", "third_party") {
    if (-not (Test-Path "$repo\$d")) {
        if ([IO.Path]::GetFullPath($repo) -eq [IO.Path]::GetFullPath($dev)) { throw "$d is missing in the development tree" }
        New-Item -ItemType Junction -Path "$repo\$d" -Target "$dev\$d" | Out-Null
    }
}

$opt = "$repo\out\build\win-arm64-vk-opt"
$rust = "$repo\launcher\target\aarch64-pc-windows-msvc\release"
if (-not $NoBuild) {
    Step "Build the optimized ARM64 game"
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
    # 12 workers OOM on the 16 GB laptop; 6 is the tested count (documentation/windows-arm64.md).
    if (-not $env:CMAKE_BUILD_PARALLEL_LEVEL) { $env:CMAKE_BUILD_PARALLEL_LEVEL = '6' }
    # Configure only when the build dir is new: a reconfigure relifts the whole game
    # (25-37 min); later runs are incremental.
    if (-not (Test-Path "$opt\CMakeCache.txt")) {
        $conf = cmd /c "tools\build\arm64\_game_build_arm64.bat configure 2>&1"
        if (-not ($conf -match 'CONFIGURE_EXIT=0')) {
            $conf | Select-Object -Last 15
            throw "ARM64 game configure failed"
        }
    }
    # Errors are merged inside cmd: Windows PowerShell turns a native program's stderr
    # (a CMake warning) into a terminating error under ErrorActionPreference Stop.
    $log = cmd /c "tools\build\arm64\_game_build_arm64.bat 2>&1"
    $log | Select-Object -Last 15
    if (-not ($log -match 'BUILD_EXIT=0')) { throw "ARM64 game build failed" }

    Step "Build the launcher"
    # RinkSide in Rust: launcher, installer (nhl-legacy-builder) and setup, cross-compiled
    # for aarch64-pc-windows-msvc. ring needs clang on PATH; the tests run in the
    # workflow before this (launcher\build.ps1's own test step trips on the empty
    # rinkside-setup harness).
    $env:Path = "$HOME\.cargo\bin;C:\Program Files\LLVM\bin;$env:Path"
    $cargoHome = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $HOME ".cargo" }
    $env:CARGO_ENCODED_RUSTFLAGS = "--remap-path-prefix=$cargoHome=cargo"
    & rustup target add aarch64-pc-windows-msvc
    if ($LASTEXITCODE) { throw "adding the aarch64-pc-windows-msvc Rust target failed" }
    Push-Location "$repo\launcher"
    try {
        & cargo build --release --locked --workspace --target aarch64-pc-windows-msvc
        if ($LASTEXITCODE) { throw "ARM64 launcher build failed" }
    } finally { Pop-Location }
}

Step "Check the ARM64 binaries"
function Assert-Arm64($path) {
    $fs = [IO.File]::OpenRead((Resolve-Path $path))
    try {
        $br = [IO.BinaryReader]::new($fs)
        $fs.Position = 0x3C
        $pe = $br.ReadInt32()
        $fs.Position = $pe + 4
        $machine = $br.ReadUInt16()
    } finally { $fs.Close() }
    if ($machine -ne 0xAA64) { throw "$path is not ARM64 (PE machine 0x$($machine.ToString('X4')))" }
}
foreach ($f in @("$opt\nhllegacy.exe", "$repo\third_party\rexglue-sdk\out\install\win-arm64-ffx\bin\rexruntime.dll",
                 "$rust\rinkside.exe", "$rust\rinkside-setup.exe", "$rust\nhl-legacy-builder.exe")) {
    Assert-Arm64 $f
}

Step "Package $Version"
# Only the newest release is kept on this PC (each is a few hundred MB).
Get-ChildItem "$repo\out\release" -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -notlike "RinkSide-$Version*" } | Remove-Item -Recurse -Force
& "$repo\tools\release\package_online.ps1" -Version $Version -Arm64 -OptBuild $opt -BasePayload $base -Server $server -RustBuild $rust
if ($NoPublish) { Write-Host "Packaged only (-NoPublish)."; return }

Step "Publish the ARM64 update"
& "$repo\tools\deploy\publish_update.ps1" -Version $Version -Platform arm64 -Zip "$repo\out\release\RinkSide-$Version-arm64.zip" -Setup "$repo\out\release\rinkside-setup-arm64.exe"
Remove-Item -Recurse -Force "$repo\out\updates" -ErrorAction SilentlyContinue  # the upload's staging copy
Write-Host "`nARM64 release $Version is live: ARM64 launchers update on their next start;"
Write-Host "new ARM64 players download $server/download/arm64 (rinkside-setup-arm64.exe)"
