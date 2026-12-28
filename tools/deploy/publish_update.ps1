# Publishes a packaged release (tools\release\package_online.ps1) as an update every
# launcher installs on its next start: the files go to the server's
# /opt/nhl/updates/<version>/ (plus .gz copies Caddy serves to the launcher), and
# /opt/nhl/updates/manifest.json, written last, lists each file's SHA-256 so
# launchers download only what changed (launcher/core/src/updater.rs).
#
#   powershell -ExecutionPolicy Bypass -File tools\deploy\publish_update.ps1 -Version 0.8.3
#     -Stage  <dir>        the unpacked release (default out\release\RinkSide-<Version>)
#     -Ssh    user@host    the server (default $env:NHL_PROD_SSH; one of the two is required)
#     -Key    <file>       SSH key (default $env:NHL_PROD_KEY; "" or neither = the SSH config's)
#     -Root   <dir>        the server's update folder (default /opt/nhl/updates;
#                          tools\release\stage.ps1 publishes to the staging VPS's)
#     -Zip    <file>       also the install zip for new players, served at
#                          https://<server>/updates/download/RinkSide.zip
#     -Setup  <file>       also RinkSide-Setup.exe (the single file players share), at
#                          https://<server>/updates/download/RinkSide-Setup.exe
#     -Platform linux      the Linux release (tools\release\package_linux.ps1) instead: its
#                          files and manifest go to /opt/nhl/updates/linux/ (the Rust
#                          launcher's Linux update folder), -Zip is the .tar.gz served as
#                          /updates/download/RinkSide-linux.tar.gz and -Setup the Linux
#                          setup, served as /updates/download/rinkside-setup-linux
#     -Platform arm64      the Windows ARM64 release (tools\release\package_online.ps1 -Arm64)
#                          instead: its files and manifest go to /opt/nhl/updates/arm64/
#                          (the ARM64 launcher's update folder), -Zip is served as
#                          /updates/download/RinkSide-arm64.zip and -Setup the ARM64 setup,
#                          served as /updates/download/rinkside-setup-arm64.exe
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$Stage = "",
    [string]$Zip = "",
    [string]$Setup = "",
    [string]$Ssh = $env:NHL_PROD_SSH,
    [string]$Key = $env:NHL_PROD_KEY,
    [ValidateSet("windows", "linux", "arm64")][string]$Platform = "windows",
    [string]$Root = "/opt/nhl/updates"
)
$ErrorActionPreference = "Stop"
if (-not $Ssh) { throw "no server: pass -Ssh user@host or set NHL_PROD_SSH" }
# -Key "" uses the SSH config's key for -Ssh (an alias such as the staging VPS's). Kept an
# array: an empty if-branch gives $null, which splats as one empty argument.
$keyArgs = @(if ($Key) { "-i"; $Key })
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$linux = $Platform -eq "linux"
$arm64 = $Platform -eq "arm64"
if (-not $Stage) { $Stage = Join-Path $repo ("out\release\RinkSide-$Version" + $(if ($linux) { "-linux" } elseif ($arm64) { "-arm64" } else { "" })) }
# Where this platform's releases live on the server, and the download names.
$remote = if ($linux) { "$Root/linux" } elseif ($arm64) { "$Root/arm64" } else { $Root }
$zipName = if ($linux) { "RinkSide-linux.tar.gz" } elseif ($arm64) { "RinkSide-arm64.zip" } else { "RinkSide.zip" }
$setupName = if ($linux) { "rinkside-setup-linux" } elseif ($arm64) { "rinkside-setup-arm64.exe" } else { "RinkSide-Setup.exe" }
if (-not (Test-Path $Stage)) { throw "no release at $Stage (run tools\release\package_online.ps1 -Version $Version)" }
# Absolute, without a trailing slash: each file's path in the manifest is cut
# from its full path at this length (a relative -Stage once published
# "cy-recomp/out/release/..." paths).
$Stage = (Resolve-Path $Stage).Path.TrimEnd('\', '/')

$out = Join-Path $repo "out\updates"
$dir = Join-Path $out $Version
Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $dir | Out-Null

# A file the live release has with the same SHA-256 is not uploaded again: the server
# hard-links it from the live release's folder (link_kept.sh). Without a live release
# (or its folder) everything is uploaded.
$sshArgs = @($keyArgs) + @("-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new", $Ssh)
$live = [Collections.Generic.Dictionary[string, string]]::new()
$liveVersion = ""
$liveJson = ssh @sshArgs "cat $remote/manifest.json 2>/dev/null"
if (-not $LASTEXITCODE -and $liveJson) {
    $liveManifest = ($liveJson -join "`n") | ConvertFrom-Json
    if ($liveManifest.version -match '^[0-9A-Za-z.+-]+$') {
        ssh @sshArgs "test -d $remote/$($liveManifest.version)"
        if (-not $LASTEXITCODE) {
            $liveVersion = $liveManifest.version
            foreach ($f in $liveManifest.files) { $live[$f.path] = $f.sha256 }
        }
    }
}

# server.txt is each player's own setting; everything else is the release.
$files = @()
$kept = @()
# The Visual C++ runtime (tools/release/package_online.ps1) is listed apart, in "vc_runtime", not in
# "files": every launcher downloads "files", and only a PC without a recent runtime should
# get these (the launcher's updater::ensure_vc_runtime fetches them before Play).
$vcNames = "msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll"
$vcRuntime = @()
foreach ($f in Get-ChildItem -Recurse -File $Stage) {
    $rel = $f.FullName.Substring($Stage.Length + 1).Replace('\', '/')
    if ($rel -eq "server.txt") { continue }
    $sha = (Get-FileHash -Algorithm SHA256 $f.FullName).Hash.ToLower()
    if ($rel -in ($vcNames | ForEach-Object { "payload/$_" })) {
        $vcRuntime += [ordered]@{ path = $rel; sha256 = $sha; size = $f.Length }
    } else {
        $files += [ordered]@{ path = $rel; sha256 = $sha; size = $f.Length }
        if ($live.ContainsKey($rel) -and $live[$rel] -eq $sha) { $kept += $rel; continue }
    }
    $dest = Join-Path $dir $rel
    New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
    Copy-Item $f.FullName $dest
    $in = [IO.File]::OpenRead($f.FullName)
    $gz = [IO.Compression.GZipStream]::new([IO.File]::Create("$dest.gz"), [IO.Compression.CompressionLevel]::Optimal)
    $in.CopyTo($gz); $gz.Dispose(); $in.Dispose()
}
# The launcher sits at the top of every release: anything else means the paths are wrong.
$launcherName = if ($linux) { "rinkside" } else { "RinkSide.exe" }
if (-not ($files | Where-Object { $_.path -eq $launcherName })) { throw "$launcherName is not at the top of $Stage" }
# What the launcher copies from its payload into the game's install folder.
# FidelityFX is disabled on ARM64 and its DLL is not in the ARM64 payload.
$install = [ordered]@{ "payload/nhllegacy.exe" = "nhllegacy.exe"; "payload/rexruntime.dll" = "rexruntime.dll" }
if (-not $arm64) {
    $install["payload/amd_fidelityfx_vk.dll"] = "amd_fidelityfx_vk.dll"
    $install["payload/shaderc_shared.dll"] = "shaderc_shared.dll"
}
$install["payload/tunables_schema.tsv"] = "tunables_schema.tsv"
$manifest = [ordered]@{
    version = $Version; published = (Get-Date).ToUniversalTime().ToString("o"); files = $files; install = $install
    vc_runtime = $vcRuntime
}
[IO.File]::WriteAllText((Join-Path $out "manifest.json"), ($manifest | ConvertTo-Json -Depth 5))

$tarFiles = @($Version, "manifest.json")
$link = ""
if ($kept) {
    # LF and a last newline: the server's `read` takes lines.
    [IO.File]::WriteAllText((Join-Path $out "kept.txt"), (($kept -join "`n") + "`n"))
    Copy-Item (Join-Path $PSScriptRoot "link_kept.sh") $out
    $tarFiles += @("kept.txt", "link_kept.sh")
    $link = "sh $Version.new/link_kept.sh $liveVersion $Version.new/$Version $Version.new/kept.txt && "
}
$tar = Join-Path (Split-Path $out) "update-$Version.tar"
tar -cf $tar -C $out @tarFiles
if ($LASTEXITCODE) { throw "tar failed" }
scp @keyArgs -o BatchMode=yes -o StrictHostKeyChecking=accept-new $tar "${Ssh}:update.tar"
if ($LASTEXITCODE) { throw "upload failed" }
# Unpack the version first; replacing manifest.json is the switch to it.
# Republishing the live version (a re-run release, a staging rebuild) renames its folder aside
# instead of deleting it first: launchers starting meanwhile see it gone only between two renames.
# Old versions are removed (all but the newest other one, by version order); only
# folders named like a version count, not download, art, linux or arm64.
ssh @sshArgs ("mkdir -p $remote && cd $remote && rm -rf $Version.new $Version.old && mkdir $Version.new && " +
    "tar -xf ~/update.tar -C $Version.new && $link" + "(test ! -e $Version || mv $Version $Version.old) && " +
    "mv $Version.new/$Version $Version && " +
    "mv $Version.new/manifest.json manifest.json.new && mv manifest.json.new manifest.json && " +
    "rm -rf $Version.new $Version.old ~/update.tar && ls -1d */ | grep -E '^[0-9]' | grep -vxF '$Version/' | sort -V | head -n -1 | xargs -r rm -rf")
if ($LASTEXITCODE) { throw "installing the update on the server failed" }
Remove-Item $tar
if ($Zip) {
    scp @keyArgs -o BatchMode=yes -o StrictHostKeyChecking=accept-new $Zip "${Ssh}:download.zip"
    if ($LASTEXITCODE) { throw "zip upload failed" }
    ssh @keyArgs -o BatchMode=yes -o StrictHostKeyChecking=accept-new $Ssh ("mkdir -p $Root/download && " +
        "mv ~/download.zip $Root/download/$zipName.new && " +
        "mv $Root/download/$zipName.new $Root/download/$zipName")
    if ($LASTEXITCODE) { throw "installing the zip on the server failed" }
}
if ($Setup) {
    scp @keyArgs -o BatchMode=yes -o StrictHostKeyChecking=accept-new $Setup "${Ssh}:setup.exe"
    if ($LASTEXITCODE) { throw "setup upload failed" }
    ssh @keyArgs -o BatchMode=yes -o StrictHostKeyChecking=accept-new $Ssh ("mkdir -p $Root/download && " +
        "mv ~/setup.exe $Root/download/$setupName.new && " +
        "chmod 644 $Root/download/$setupName.new && " +
        "mv $Root/download/$setupName.new $Root/download/$setupName")
    if ($LASTEXITCODE) { throw "installing the setup on the server failed" }
}
Write-Host "Published $Version for $Platform ($($files.Count) files, $($files.Count - $kept.Count) uploaded). Launchers update on their next start."
