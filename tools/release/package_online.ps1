# Package RinkSide (NHL Legacy online): launcher + installer + payload.
#
# Players download one zip, run RinkSide.exe, sign in, point it at
# their own ISO, and play offline / LAN / online. No game files ship in here.
#
# Inputs:
#   -OptBuild    optimized game build (tools\build\_build_vk_opt.bat)  -> payload\nhllegacy.exe
#   -BasePayload an earlier release's payload\ for the .big extractor, ffmpeg and the
#                tunables schema (these come from outside this repo)
#
#   The launcher, installer and setup are the Tauri apps in launcher,
#   built with launcher\build.ps1.
#   -RustBuild   where they were built (default launcher\target\release)
#   -Arm64       the native Windows ARM64 release instead: the ARM64 game build
#                (out\build\win-arm64-vk-opt) and SDK runtime (win-arm64-ffx), no
#                amd_fidelityfx_vk.dll (FidelityFX is disabled on ARM64), README.arm64.txt,
#                port_build win-arm64-vk-opt, the ARM64 Visual C++ runtime, and
#                out\release\RinkSide-<Version>-arm64.zip + rinkside-setup-arm64.exe
#                (published to /updates/arm64 by publish_update.ps1 -Platform arm64).
#
#   powershell -ExecutionPolicy Bypass -File tools\release\package_online.ps1 -Version 0.7.0
param(
    [string]$Version = "0.7.0",
    [string]$OptBuild = "",
    [string]$SdkInstall = "",
    [Parameter(Mandatory = $true)][string]$BasePayload,
    [string]$Server = "",  # match server URL players connect to (server.txt)
    [string]$OutDir = "out\release",
    [string]$RustBuild = "launcher\target\release",
    # Visual C++ runtime (VC\Redist\MSVC\<ver>\x64\Microsoft.VC143.CRT; arm64 with -Arm64);
    # found with vswhere when empty.
    [string]$VcCrt = "",
    [switch]$Arm64
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
function Resolve-RepoPath($p) { if ([IO.Path]::IsPathRooted($p)) { $p } else { Join-Path $repo $p } }
if (-not $OptBuild) { $OptBuild = if ($Arm64) { "out\build\win-arm64-vk-opt" } else { "out\build\win-amd64-vk-opt" } }
if (-not $SdkInstall) { $SdkInstall = if ($Arm64) { "third_party\rexglue-sdk\out\install\win-arm64-ffx" } else { "third_party\rexglue-sdk\out\install\win-amd64-ffx" } }
$opt = Resolve-RepoPath $OptBuild; $sdk = Resolve-RepoPath $SdkInstall; $out = Resolve-RepoPath $OutDir
$rs = Resolve-RepoPath $RustBuild

$name = "RinkSide-$Version" + $(if ($Arm64) { "-arm64" } else { "" })
$stage = Join-Path $out $name
Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
$payload = Join-Path $stage "payload"
New-Item -ItemType Directory -Force (Join-Path $payload "extractor") | Out-Null

function Need($path) {
    if (-not (Test-Path $path)) { throw "missing: $path" }
    $path
}

# The SDK runtime must carry this repo's tools\sdk\ patches. A rexruntime.dll from an
# older SDK still runs but brings old bugs back (v0.32.14/15 shipped a Dec 7 DLL
# and the 1080p equipment dot grid of PR #311 returned). Each marker is a string
# only a patched DLL contains.
$sdkMarkers = @(
    "NHL_VK_READBACK_DUMP_DIR"   # tools/sdk/rexglue-vk-resolution-scale-1-5x.patch (1080p readback dots fix)
)
$rtText = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes((Need "$sdk\bin\rexruntime.dll")))
foreach ($m in $sdkMarkers) {
    if ($rtText.IndexOf($m, [StringComparison]::Ordinal) -lt 0) {
        throw "$sdk\bin\rexruntime.dll lacks '$m': it was built from an SDK without the current tools\sdk\ patches (re-run setup_sdk and rebuild the SDK)"
    }
}
$rtText = $null

# --- Top level: what the player runs -------------------------------------------
# Single programs: no SDL3.dll, and the installer needs no runtime DLLs.
# The launcher draws with Windows' own WebView2 (part of Windows 10 and 11).
Copy-Item (Need "$rs\rinkside.exe") (Join-Path $stage "RinkSide.exe")
Copy-Item (Need "$rs\nhl-legacy-builder.exe") $stage

# --- Payload: installed next to the game by the builder -------------------------
Copy-Item (Need "$opt\nhllegacy.exe") $payload
Copy-Item (Need "$sdk\bin\rexruntime.dll") $payload
# FidelityFX is disabled on ARM64: the bilinear path is used, and the DLL is x64.
if (-not $Arm64) { Copy-Item (Need "$sdk\bin\amd_fidelityfx_vk.dll") $payload }
# The new graphics engine's shader compiler, from the Vulkan SDK (x64). Without it the launcher hides that engine.
if (-not $Arm64) {
    $vulkanSdk = if ($env:VULKAN_SDK) { $env:VULKAN_SDK } else { (Get-ChildItem C:\VulkanSDK -Directory | Sort-Object Name | Select-Object -Last 1).FullName }
    Copy-Item (Need "$vulkanSdk\Bin\shaderc_shared.dll") $payload
}
foreach ($f in "ffmpeg.exe", "ffmpeg-LICENSE.txt", "tunables_schema.tsv") {
    Copy-Item (Need "$BasePayload\$f") $payload
}
Copy-Item (Need "$BasePayload\extractor\*") (Join-Path $payload "extractor")

$exeHash = (Get-FileHash -Algorithm SHA256 "$payload\nhllegacy.exe").Hash.ToLower()
$baseManifest = Get-Content (Need "$BasePayload\manifest.toml") -Raw
$xexHash = [regex]::Match($baseManifest, 'sha256\s*=\s*"([0-9a-f]{64})"').Groups[1].Value
$xexSize = [regex]::Match($baseManifest, 'size_bytes\s*=\s*(\d+)').Groups[1].Value
if (-not $xexHash) { throw "no xex sha256 in $BasePayload\manifest.toml" }
@"
# RinkSide payload manifest - generated by tools/release/package_online.ps1.
# Pins the exact game build this release's port was recompiled from.

[tool]
version      = "$Version"
sdk_version  = "0.8.1"
port_build   = "$(if ($Arm64) { "win-arm64-vk-opt" } else { "win-amd64-vk-opt" })"
runtime_dll  = "rexruntime.dll"

[xex]
title        = "NHL Legacy (vanilla)"
sha256       = "$xexHash"
size_bytes   = $xexSize

[port]
exe          = "nhllegacy.exe"
exe_sha256   = "$exeHash"
"@ | Set-Content -Encoding ascii (Join-Path $payload "manifest.toml")

if ($Server) { [IO.File]::WriteAllText((Join-Path $stage "server.txt"), $Server) }

# --- Docs ------------------------------------------------------------------------
Copy-Item (Need (Join-Path $PSScriptRoot $(if ($Arm64) { "README.arm64.txt" } else { "README.online.txt" }))) (Join-Path $stage "README.txt")
$notices = Get-Content (Need (Join-Path $PSScriptRoot "THIRD-PARTY-NOTICES.txt")) -Raw
$notices += @"

------------------------------------------------------------------------------
Tauri, wry and tao (MIT / Apache-2.0) - https://tauri.app - the launcher
  and setup windows
Archivo (SIL Open Font License 1.1) - the launcher and setup typeface
Rust crates: ureq, rustls, serde_json, sha2, memmap2, zip, tar, flate2 and
  others (MIT / Apache-2.0); see launcher/Cargo.lock
"@
$notices | Set-Content -Encoding utf8 (Join-Path $stage "THIRD-PARTY-NOTICES.txt")

# --- Zip -------------------------------------------------------------------------
$zip = Join-Path $out "$name.zip"
Remove-Item $zip -ErrorAction SilentlyContinue
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal
$size = [math]::Round((Get-Item $zip).Length / 1MB)
# The Visual C++ runtime the game and rexruntime.dll import, for PCs without a recent one:
# in the staged payload (what publish_update.ps1 publishes) but not in the zip. The launcher
# downloads it into the game folder before Play only when Windows' own is missing or older
# than the game's toolset (updater::ensure_vc_runtime); the update skips it otherwise.
# Beside the exe the loader takes it before a broken or stray system copy (0xC0000142).
# The Rust launcher, setup and installer link the runtime statically and need none.
if (-not $VcCrt) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products * -property installationPath
    $VcCrt = Get-ChildItem "$vs\VC\Redist\MSVC\*\$(if ($Arm64) { "arm64" } else { "x64" })\Microsoft.VC143.CRT" -Directory |
        Sort-Object { [version]($_.Parent.Parent.Name) } | Select-Object -Last 1 -ExpandProperty FullName
    if (-not $VcCrt) { throw "no Visual C++ redist under '$vs\VC\Redist\MSVC' - pass -VcCrt" }
}
foreach ($f in "msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll") {
    Copy-Item (Need "$VcCrt\$f") $payload
}
# Launchers from before the rename ("NHL Legacy Online.exe") update themselves by
# name: the update (not the zip) also carries the launcher under that name; it
# hands over to RinkSide.exe, which then removes it. No ARM64 launcher predates
# the rename.
if (-not $Arm64) { Copy-Item "$stage\RinkSide.exe" "$stage\NHL Legacy Online.exe" }
# The one file players share: downloads this zip from the server.
$setupName = if ($Arm64) { "rinkside-setup-arm64.exe" } else { "RinkSide-Setup.exe" }
Copy-Item (Need "$rs\rinkside-setup.exe") (Join-Path $out $setupName)
Write-Host "Packaged $zip ($size MB) and $setupName"
