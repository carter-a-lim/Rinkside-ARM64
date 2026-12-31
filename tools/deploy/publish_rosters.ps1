# Publishes the community rosters, pictures and audio that every launcher installs
# on its own (Install tab / before Play): what tools/content/roster_default.py put in the
# game folder's _mods becomes
#   the roster pack   /opt/nhl/match/latest.nhlpack   (tools/content/roster_pack.py)
#   picture packs     /opt/nhl/updates/art/            (tools/content/art_pack.py)
# Use the unexpanded December 30 staging inputs (documentation/game/echl.md).
# The publisher includes the community roster, menus and expansion art by default.
# art_pack.py generates the English commentary from _compiled before packaging.
# RINKSIDE_VGMSTREAM overrides the decoder (Windows can fetch a verified copy).
# The 2026-27 jerseys (a launcher option, tools/content/jerseys_x360.py) are packed from
# out\jerseys2627 when it is there:
#   python tools\content\jerseys_x360.py --game <game> --mod "<...>\26-27 Conversion.zip.zip" --out out\jerseys2627 --puckpeak <repo>
#
#   powershell -ExecutionPolicy Bypass -File tools\deploy\publish_rosters.ps1 -Game "C:\...\NHL Legacy\game"
#     -Name   <text>       the pack's name in the launcher (default "Puck Peak 2026-27")
#     -Ssh    user@host    the server (default $env:NHL_PROD_SSH; one of the two is required)
#     -Key    <file>       SSH key (default $env:NHL_PROD_KEY; neither = the SSH config's)
#     -NoExpansion        package the staged roster and pictures without the ECHL/NCAA overlay
#     -NoJerseys2627       publish without the 2026-27 jerseys option (it is removed from the server)
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [string]$Name = "Puck Peak 2026-27",
    [string]$Ssh = $env:NHL_PROD_SSH,
    [string]$Key = $env:NHL_PROD_KEY,
    [switch]$Expansion,  # Accepted for existing publish commands.
    [switch]$NoExpansion,
    [switch]$NoJerseys2627
)
$ErrorActionPreference = "Stop"
if ($Expansion -and $NoExpansion) { throw "-Expansion and -NoExpansion cannot be combined" }
if (-not $Ssh) { throw "no server: pass -Ssh user@host or set NHL_PROD_SSH" }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$out = Join-Path $repo "out\rosters"
New-Item -ItemType Directory -Force $out | Out-Null
$opts = @(if ($Key) { "-i"; $Key }) + @("-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new")

$contentArgs = @(if (-not $NoExpansion) { "--expansion" })
python (Join-Path $repo "tools\content\roster_pack.py") --game $Game --name $Name --out "$out\latest.nhlpack" @contentArgs
if ($LASTEXITCODE) { throw "roster pack failed" }
$options = @()
$jerseys = Join-Path $repo "out\jerseys2627"
# Without it the server loses the option and every launcher falls back to the Puck Peak
# jerseys (0.23.0 was published from a checkout that had no out\jerseys2627).
if (Test-Path $jerseys) { $options += @("--option", "jerseys2627=$jerseys") }
elseif (-not $NoJerseys2627) { throw "$jerseys is missing: build it (see the top of this script) or copy it from the dev tree; -NoJerseys2627 publishes without the 2026-27 jerseys" }
python (Join-Path $repo "tools\content\art_pack.py") --game $Game --out "$out\art" --require-commentary @options @contentArgs
if ($LASTEXITCODE) { throw "picture packs failed" }

# Pictures first: a roster that names new photos arrives after them. A chunk's name
# carries its SHA-256, so only chunks (and .gz copies) the server lacks are uploaded;
# art_install.sh switches the index files last.
$art = Join-Path $out "art"
$onServer = @(ssh @opts $Ssh "ls -1 /opt/nhl/updates/art 2>/dev/null || true")
$chunks = @(Get-ChildItem -File $art -Filter *.nhlpack* | ForEach-Object Name)
$newChunks = @($chunks | Where-Object { $onServer -cnotcontains $_ })
$upload = $newChunks + @(Get-ChildItem -File $art -Filter *.json | ForEach-Object Name)
Copy-Item (Join-Path $PSScriptRoot "art_install.sh") $art
$list = Join-Path $out "art-upload.txt"
[IO.File]::WriteAllText($list, (($upload + "art_install.sh") -join "`n") + "`n")
$tar = Join-Path $out "art.tar"
Remove-Item $tar -ErrorAction SilentlyContinue
tar -cf $tar -C $art -T $list
if ($LASTEXITCODE) { throw "tar failed" }
scp @opts $tar "${Ssh}:art.tar"
if ($LASTEXITCODE) { throw "upload failed" }
ssh @opts $Ssh ("rm -rf ~/art && mkdir ~/art && tar -xf ~/art.tar -C ~/art && rm ~/art.tar && " +
    "sh ~/art/art_install.sh /opt/nhl/updates/art ~/art && rm -rf ~/art")
if ($LASTEXITCODE) { throw "installing the pictures on the server failed" }
Remove-Item $tar, $list
Write-Host "Pictures: uploaded $($newChunks.Count) of $($chunks.Count) chunk files."

scp @opts "$out\latest.nhlpack" "${Ssh}:latest.nhlpack"
if ($LASTEXITCODE) { throw "upload failed" }
ssh @opts $Ssh "sudo install -o nhl -g nhl -m 644 ~/latest.nhlpack /opt/nhl/match/latest.nhlpack && rm ~/latest.nhlpack"
if ($LASTEXITCODE) { throw "installing the roster pack on the server failed" }
Write-Host "Published: launchers pick up the rosters before their next game and the pictures in the background."
