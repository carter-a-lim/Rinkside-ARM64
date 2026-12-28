# Builds RinkSide in Rust (launcher, setup, installer) for release.
#
#   powershell -ExecutionPolicy Bypass -File launcher\build.ps1 [-Linux [-Distro rinkside-jammy]]
#
# Windows programs land in launcher\target\release (rinkside.exe,
# rinkside-setup.exe, nhl-legacy-builder.exe). The launcher and setup are Tauri
# apps that draw with Windows' own WebView2.
#
# -Linux also builds the Linux programs (build-linux.sh: the launcher and setup
# as AppImages, and the installer) in the Ubuntu 22.04 WSL distro $Distro, set
# up once with wsl-setup.sh, and copies them to launcher\target\linux.
# They run on glibc 2.35 and newer (Ubuntu 22.04, current SteamOS and Bazzite).
param(
    [switch]$Linux,
    [string]$Distro = "rinkside-jammy"
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot

# Dependencies' source paths end up in the programs (panic messages): name
# the Cargo home "cargo" there, not the build account's home folder.
$cargoHome = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $HOME ".cargo" }
# The same for the Rust toolchain: with its rust-src component installed, the standard
# library's paths are the local ones. (Flags are separated by 0x1f.)
$rustupHome = if ($env:RUSTUP_HOME) { $env:RUSTUP_HOME } else { Join-Path $HOME ".rustup" }
$env:CARGO_ENCODED_RUSTFLAGS = "--remap-path-prefix=$cargoHome=cargo", "--remap-path-prefix=$rustupHome=rustup" -join [char]0x1f

Push-Location $here
try {
    cargo build --release --workspace
    if ($LASTEXITCODE -ne 0) { throw "cargo build (Windows) failed" }
    cargo test --release --workspace -q
    if ($LASTEXITCODE -ne 0) { throw "cargo test (Windows) failed" }
} finally {
    Pop-Location
}
Write-Host "Windows: $here\target\release" -ForegroundColor Green

if ($Linux) {
    $out = Join-Path $here "target\linux"
    New-Item -ItemType Directory -Force $out | Out-Null
    $full = (Resolve-Path $here).Path
    $wslPath = "/mnt/" + $full.Substring(0, 1).ToLower() + $full.Substring(2).Replace('\', '/')
    # A copy in the Linux home: building on /mnt/c is slow, and the Windows and
    # Linux build caches must not mix.
    $script = "set -e; . `$HOME/.cargo/env; mkdir -p `$HOME/rinkside-linux; " +
              "rsync -a --delete --exclude target --exclude gen '$wslPath/' `$HOME/rinkside-linux/launcher/; " +
              "bash `$HOME/rinkside-linux/launcher/build-linux.sh; " +
              "cp `$HOME/rinkside-linux/launcher/target/linux/* '$wslPath/target/linux/'"
    # --exec: no outer shell, which would expand $HOME before bash does.
    wsl -d $Distro --exec bash -c $script
    if ($LASTEXITCODE -ne 0) { throw "the Linux build in WSL ($Distro) failed (above; a new distro is set up with launcher\wsl-setup.sh)" }
    Write-Host "Linux: $out" -ForegroundColor Green
}
