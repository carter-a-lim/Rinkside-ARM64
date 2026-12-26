# Offline rehearsal of the Windows ARM64 update channel with a dummy game:
#   package_online.ps1 -Arm64 -> publish_update.ps1 -Platform arm64 -> the real updater.
#
# No network, no SSH and no real game files: a dummy ARM64 release is staged from
# made-up inputs, published to a fake server home (ssh/scp are PowerShell functions
# that run the remote commands in Git Bash with HOME set to that home), served over
# loopback HTTP, and installed by the launcher's updater (launcher/core/examples/
# update_resume) into a dummy launcher folder and game install.
#
# Passes when: the ARM64 stage has no amd_fidelityfx_vk.dll, port_build
# win-arm64-vk-opt and README.arm64.txt; publish_update.ps1 -Platform arm64 writes
# ~/updates/arm64/manifest.json with the ARM64 install map and the zip/setup under
# download/; the updater requests /updates/arm64/..., replaces the launcher files,
# copies the payload into the install folder and every file matches the manifest's
# SHA-256; and the x64 channel (/updates/manifest.json) is untouched.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\arm64_update_rehearsal.ps1 [-Out <dir>]
# Report: <Out>\report.json, the HTTP server's requests in <Out>\http.log.
param(
    [string]$Out = ""
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not $Out) { $Out = Join-Path $repo ("out\e2e\arm64-update-rehearsal-" + (Get-Date -Format "yyyyMMdd-HHmmss")) }
$Out = [IO.Path]::GetFullPath($Out)
Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $Out | Out-Null
$work = Join-Path $Out "work"
$version = "9.9.9"
$checks = [ordered]@{}

function Check([string]$name, [bool]$ok) { $checks[$name] = $ok }
function Sha([string]$path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() }
function Write-Bytes([string]$path, [string]$text, [int]$repeat = 1) {
    New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    [IO.File]::WriteAllBytes($path, [Text.Encoding]::ASCII.GetBytes(($text * $repeat)))
}

$bash = @("C:\Program Files\Git\bin\bash.exe", "C:\Program Files\Git\usr\bin\bash.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $bash) { throw "Git Bash (bash.exe) is needed for the fake server's remote commands" }
$python = (Get-Command python -ErrorAction SilentlyContinue).Source
$pythonArgs = @()
if (-not $python) {
    $python = (Get-Command py -ErrorAction SilentlyContinue).Source
    $pythonArgs = @("-3")
}
if (-not $python) { throw "Python is needed for the rehearsal's loopback HTTP server" }
$llvm = "C:\Program Files\LLVM\bin"
if (Test-Path $llvm) { $env:Path = "$llvm;$env:Path" }
# publish_update.ps1 packs the upload with `tar`: Windows' bsdtar, not Git Bash's GNU
# tar (which reads a C:\ path as a remote host when the shell's PATH comes first).
$env:Path = "C:\Windows\System32;$env:Path"

# --- Dummy release inputs ---------------------------------------------------------
$inputs = Join-Path $work "inputs"
$opt = Join-Path $inputs "opt"; $sdk = Join-Path $inputs "sdk"; $base = Join-Path $inputs "base"
$rust = Join-Path $inputs "rust"; $vc = Join-Path $inputs "vc"
Write-Bytes (Join-Path $opt "nhllegacy.exe") "dummy arm64 game program`n" 2000
Write-Bytes (Join-Path $sdk "bin\rexruntime.dll") "dummy arm64 runtime NHL_VK_READBACK_DUMP_DIR`n" 500
Write-Bytes (Join-Path $sdk "bin\amd_fidelityfx_vk.dll") "dummy x64 fidelityfx`n" 10
Write-Bytes (Join-Path $base "ffmpeg.exe") "dummy ffmpeg`n" 10
Write-Bytes (Join-Path $base "ffmpeg-LICENSE.txt") "ffmpeg license`n"
Write-Bytes (Join-Path $base "tunables_schema.tsv") "name`ttype`n" 5
Write-Bytes (Join-Path $base "extractor\extract_big_cli.exe") "dummy extractor`n"
Write-Bytes (Join-Path $base "extractor\quickbms.exe") "dummy quickbms`n"
Write-Bytes (Join-Path $base "extractor\fightnight.bms") "dummy bms`n"
[IO.File]::WriteAllText((Join-Path $base "manifest.toml"), "[tool]`nversion = `"0.0.0`"`n`n[xex]`nsha256 = `"$('a' * 64)`"`nsize_bytes = 10448896`n")
Write-Bytes (Join-Path $rust "rinkside.exe") "dummy arm64 launcher`n" 100
Write-Bytes (Join-Path $rust "nhl-legacy-builder.exe") "dummy arm64 builder`n" 100
Write-Bytes (Join-Path $rust "rinkside-setup.exe") "dummy arm64 setup`n" 100
foreach ($f in "msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll") {
    Write-Bytes (Join-Path $vc $f) "dummy arm64 $f`n" 10
}

# --- Package the ARM64 release ----------------------------------------------------
$release = Join-Path $work "release"
& (Join-Path $repo "tools\release\package_online.ps1") -Version $version -Arm64 -BasePayload $base `
    -OptBuild $opt -SdkInstall $sdk -RustBuild $rust -OutDir $release -VcCrt $vc
$stage = Join-Path $release "RinkSide-$version-arm64"
$zip = Join-Path $release "RinkSide-$version-arm64.zip"
$setup = Join-Path $release "rinkside-setup-arm64.exe"
Check "stage_exists" (Test-Path $stage)
Check "zip_exists" (Test-Path $zip)
Check "setup_exists" (Test-Path $setup)
Check "no_fidelityfx_in_payload" (-not (Test-Path (Join-Path $stage "payload\amd_fidelityfx_vk.dll")))
Check "no_legacy_launcher_name" (-not (Test-Path (Join-Path $stage "NHL Legacy Online.exe")))
Check "arm64_game_in_payload" ((Sha (Join-Path $stage "payload\nhllegacy.exe")) -eq (Sha (Join-Path $opt "nhllegacy.exe")))
Check "arm64_runtime_in_payload" ((Sha (Join-Path $stage "payload\rexruntime.dll")) -eq (Sha (Join-Path $sdk "bin\rexruntime.dll")))
Check "arm64_vc_runtime_in_payload" ((Test-Path (Join-Path $stage "payload\msvcp140.dll")) -and (Test-Path (Join-Path $stage "payload\vcruntime140.dll")))
$manifestToml = Get-Content (Join-Path $stage "payload\manifest.toml") -Raw
Check "manifest_port_build_arm64" ($manifestToml -match 'port_build\s*=\s*"win-arm64-vk-opt"')
Check "stage_manifest_version" ($manifestToml -match "version\s*=\s*`"$([regex]::Escape($version))`"")
Check "manifest_exe_sha256" ($manifestToml -match "exe_sha256\s*=\s*`"$(Sha (Join-Path $opt 'nhllegacy.exe'))`"")
Check "readme_is_arm64" ((Get-Content (Join-Path $stage "README.txt") -Raw) -eq (Get-Content (Join-Path $repo "tools\release\README.arm64.txt") -Raw))
Check "setup_is_arm64_build" ((Sha $setup) -eq (Sha (Join-Path $rust "rinkside-setup.exe")))

# --- Publish to a fake server home -------------------------------------------------
# publish_update.ps1 calls `ssh` and `scp`: these functions stand in for them and run
# the remote shell commands in Git Bash with HOME set to the fake server home, so the
# script's own manifest, kept-file and pruning logic runs unchanged.
$remoteHome = Join-Path $work "remote-home"
New-Item -ItemType Directory -Force $remoteHome | Out-Null
$posixHome = "/" + $remoteHome.Substring(0, 1).ToLower() + $remoteHome.Substring(2).Replace("\", "/")
# Global: the functions are called from publish_update.ps1's own script scope.
$global:RehearsalHome = $remoteHome
$global:RehearsalPosixHome = $posixHome
$global:RehearsalBash = $bash
function ssh {
    $ErrorActionPreference = "Continue"
    $a = @($args)
    $i = 0
    while ($i -lt $a.Count -and "$($a[$i])".StartsWith("-")) {
        if ($a[$i] -in @("-i", "-o", "-p", "-l", "-F", "-J", "-L", "-R", "-D", "-c", "-m", "-b", "-E", "-e", "-I", "-O", "-Q", "-S", "-W", "-w", "-B", "-P")) { $i += 2 } else { $i += 1 }
    }
    $i++  # the host
    $command = (@($a[$i..($a.Count - 1)]) -join " ")
    $env:HOME = $global:RehearsalPosixHome
    & $global:RehearsalBash -c $command
}
function scp {
    $ErrorActionPreference = "Continue"
    $a = @($args)
    $i = 0
    while ($i -lt $a.Count -and "$($a[$i])".StartsWith("-")) {
        if ($a[$i] -in @("-i", "-o", "-p", "-l", "-F", "-c", "-P", "-S", "-J")) { $i += 2 } else { $i += 1 }
    }
    $src = $a[$i]; $dst = $a[$i + 1]
    $rel = $dst -replace '^[^:]*:', ''
    $to = Join-Path $global:RehearsalHome $rel
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item -LiteralPath $src -Destination $to -Force
    $global:LASTEXITCODE = 0
}
$publish = Join-Path $repo "tools\deploy\publish_update.ps1"
$env:HOME = $posixHome
& $publish -Version $version -Platform arm64 -Stage $stage -Zip $zip -Setup $setup -Ssh "rehearsal@fake" -Key "" -Root "~/updates"
$manifestPath = Join-Path $remoteHome "updates\arm64\manifest.json"
Check "arm64_manifest_published" (Test-Path $manifestPath)
Check "x64_channel_untouched" (-not (Test-Path (Join-Path $remoteHome "updates\manifest.json")))
Check "linux_channel_untouched" (-not (Test-Path (Join-Path $remoteHome "updates\linux")))
$m = Get-Content $manifestPath -Raw | ConvertFrom-Json
$paths = @($m.files | ForEach-Object { $_.path })
Check "published_manifest_version" ($m.version -eq $version)
Check "manifest_has_launcher" ($paths -contains "RinkSide.exe" -and $paths -contains "nhl-legacy-builder.exe")
Check "manifest_has_arm64_payload" ($paths -contains "payload/nhllegacy.exe" -and $paths -contains "payload/rexruntime.dll" -and $paths -contains "payload/tunables_schema.tsv")
Check "manifest_has_no_fidelityfx" (-not ($paths -contains "payload/amd_fidelityfx_vk.dll"))
Check "manifest_has_no_legacy_name" (-not ($paths -contains "NHL Legacy Online.exe"))
$installNames = @($m.install.PSObject.Properties | ForEach-Object { $_.Name })
Check "install_map_arm64" ($m.install.'payload/nhllegacy.exe' -eq "nhllegacy.exe" -and $m.install.'payload/rexruntime.dll' -eq "rexruntime.dll" -and $m.install.'payload/tunables_schema.tsv' -eq "tunables_schema.tsv" -and -not ($installNames -contains "payload/amd_fidelityfx_vk.dll"))
$vcPaths = @($m.vc_runtime | ForEach-Object { $_.path })
Check "vc_runtime_listed" (@("payload/msvcp140.dll", "payload/msvcp140_atomic_wait.dll", "payload/vcruntime140.dll", "payload/vcruntime140_1.dll" | Where-Object { -not ($vcPaths -contains $_) }).Count -eq 0)
$bad = @($m.files | Where-Object {
    $f = Join-Path $remoteHome ("updates\arm64\$version\" + ($_.path -replace '/', '\'))
    -not (Test-Path $f) -or (Sha $f) -ne $_.sha256 -or -not (Test-Path "$f.gz")
})
Check "published_files_match_manifest" ($bad.Count -eq 0)
Check "zip_published" ((Test-Path (Join-Path $remoteHome "updates\download\RinkSide-arm64.zip")) -and (Sha (Join-Path $remoteHome "updates\download\RinkSide-arm64.zip")) -eq (Sha $zip))
Check "setup_published" ((Test-Path (Join-Path $remoteHome "updates\download\rinkside-setup-arm64.exe")) -and (Sha (Join-Path $remoteHome "updates\download\rinkside-setup-arm64.exe")) -eq (Sha $setup))
# Republishing the live version keeps unchanged files hard-linked from its folder.
& $publish -Version $version -Platform arm64 -Stage $stage -Zip $zip -Setup $setup -Ssh "rehearsal@fake" -Key "" -Root "~/updates"
$m2 = Get-Content $manifestPath -Raw | ConvertFrom-Json
$bad2 = @($m2.files | Where-Object {
    $f = Join-Path $remoteHome ("updates\arm64\$version\" + ($_.path -replace '/', '\'))
    -not (Test-Path $f) -or (Sha $f) -ne $_.sha256
})
Check "republish_keeps_files" ($m2.version -eq $version -and $bad2.Count -eq 0)

# --- Serve it and run the real updater ---------------------------------------------
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()
$httpLog = Join-Path $Out "http.log"
$httpOut = Join-Path $Out "http.out"
$reqs = @()
$server = Start-Process -FilePath $python -ArgumentList (@($pythonArgs) + @("-u", "-m", "http.server", "--bind", "127.0.0.1", "--directory", "`"$remoteHome`"", "$port")) `
    -PassThru -WindowStyle Hidden -RedirectStandardError $httpLog -RedirectStandardOutput $httpOut
try {
    $deadline = (Get-Date).AddSeconds(20)
    $ready = $false
    while (-not $ready -and (Get-Date) -lt $deadline) {
        try {
            $resp = Invoke-WebRequest -UseBasicParsing -Uri "http://127.0.0.1:$port/updates/arm64/manifest.json" -TimeoutSec 2
            $ready = $resp.StatusCode -eq 200
        } catch {}
        if (-not $ready) { Start-Sleep -Milliseconds 200 }
    }
    if (-not $ready) { throw "the rehearsal HTTP server did not start" }

    Push-Location (Join-Path $repo "launcher")
    try {
        cargo build --release --locked -q -p rinkside-core --example update_resume
        if ($LASTEXITCODE) { throw "building update_resume failed" }
    } finally { Pop-Location }
    # Run a copy under a neutral name: some machines' security policies refuse to
    # start an executable whose name contains "update" without elevation.
    $driver = Join-Path $work "rehearsal_driver.exe"
    Copy-Item (Join-Path $repo "launcher\target\release\examples\update_resume.exe") $driver -Force

    $app = Join-Path $work "app"
    $install = Join-Path $work "install"
    New-Item -ItemType Directory -Force $app, $install | Out-Null
    Write-Bytes (Join-Path $app "RinkSide.exe") "old launcher`n" 10
    Write-Bytes (Join-Path $app "payload\nhllegacy.exe") "old game`n" 10
    Write-Bytes (Join-Path $install "nhllegacy.exe") "old installed game`n" 10
    Write-Bytes (Join-Path $install "rexruntime.dll") "old installed runtime`n" 10
    Write-Bytes (Join-Path $install "amd_fidelityfx_vk.dll") "x64 fidelityfx stays`n" 10
    $oldFfx = Sha (Join-Path $install "amd_fidelityfx_vk.dll")

    $zipOut = Join-Path $work "downloaded.zip"
    $json = & $driver "http://127.0.0.1:$port" $app "/updates/download/RinkSide-arm64.zip" $zipOut $install
    if ($LASTEXITCODE) { throw "update_resume failed ($LASTEXITCODE)" }
    $r = ($json -join "`n") | ConvertFrom-Json
    Check "update_ok" ([bool]$r.update.ok -and $r.update.version -eq $version -and $r.update.changed -gt 0)
    $got = @{}; foreach ($f in $r.files) { $got[$f.path] = $f.sha256 }
    $badApp = @($m.files | Where-Object { $got[$_.path] -ne $_.sha256 })
    Check "app_files_match_manifest" ($badApp.Count -eq 0)
    Check "install_game_updated" ((Sha (Join-Path $install "nhllegacy.exe")) -eq (Sha (Join-Path $opt "nhllegacy.exe")))
    Check "install_runtime_updated" ((Sha (Join-Path $install "rexruntime.dll")) -eq (Sha (Join-Path $sdk "bin\rexruntime.dll")))
    Check "install_tunables_updated" ((Sha (Join-Path $install "tunables_schema.tsv")) -eq (Sha (Join-Path $base "tunables_schema.tsv")))
    Check "install_fidelityfx_untouched" ((Test-Path (Join-Path $install "amd_fidelityfx_vk.dll")) -and (Sha (Join-Path $install "amd_fidelityfx_vk.dll")) -eq $oldFfx)
    Check "setup_zip_downloaded" ((Sha $zipOut) -eq (Sha $zip))
    Check "hashes_cache_written" (Test-Path (Join-Path $app "hashes.json"))

    $reqs = @(Get-Content $httpLog | ForEach-Object { if ($_ -match '"GET (\S+) HTTP/') { $Matches[1] } })
    Check "requested_arm64_manifest" ($reqs -contains "/updates/arm64/manifest.json")
    Check "requested_arm64_files" (@($reqs | Where-Object { $_ -like "/updates/arm64/$version/*" }).Count -ge 5)
    Check "never_requested_x64_channel" (@($reqs | Where-Object { $_ -eq "/updates/manifest.json" -or $_ -like "/updates/$version/*" }).Count -eq 0)
    Check "only_arm64_paths" (@($reqs | Where-Object { $_ -notlike "/updates/arm64/*" -and $_ -ne "/updates/download/RinkSide-arm64.zip" }).Count -eq 0)
} finally {
    Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
    $env:HOME = $null
}

$pass = -not ($checks.Values -contains $false)
[ordered]@{ pass = $pass; checks = $checks; requests = $reqs } | ConvertTo-Json -Depth 6 | Set-Content (Join-Path $Out "report.json") -Encoding utf8
$checks.GetEnumerator() | ForEach-Object { "{0,-30} {1}" -f $_.Key, $_.Value }
"report: $Out\report.json"
if ($pass) { "PASS" } else { "FAIL"; exit 1 }
