# Player mods E2E (documentation/game/mods.md): boots a light copy of a game root with a test mod in
# <game>\mods and checks, from the game log and screenshots, that:
#   - the mod folder is read (an off folder, "_off-mod", is not), its files are served, and RinkSide's
#     boot splash / PRESS START / Utah logo + names yield to the mod's files;
#   - the Xenia-format patch (the TU1 crowd + team-order patches people share) sets the crowd and team-order
#     limits, an unknown code patch is refused, and a data patch (patches\patches.txt) is written;
#   - Seattle (30) gets its own crowd textures (the mod's) and the team list order follows the patch;
#   - online play is off while mods are on (NHL_ONLINE=1 is set, the log says off), and on again without
#     the mod (-NoMods: the control run, which must show none of the above).
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\mods_check.ps1 -Exe <nhllegacy.exe> -GameRoot <game> [-NoMods]
#
# The test copy is light (640x360 window, lowest settings, muted). It walks the first-run prompts, the title, Play >
# Play Now, puts the pad on the home team, shoots the team select while it pages that team (DOWN), goes back to
# Seattle (UP x (-PageShots - -SeattleSteps)), then plays a few
# seconds of the match (Seattle at home: its crowd). Artifacts: out\mods-check\<tag>\ (report.txt with PASS/FAIL per
# check, game.log, the shots, the mod folder as tested).
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [switch]$NoMods,
    [switch]$MusicOverlay,       # launcher bank alone with -NoMods, or alongside the test mod
    [switch]$Offline,             # no NHL_ONLINE: without mods and without a server, online's "servers not available"
                                  # popup would take a press of the menu walk (the control's online check is a run without)
    [int]$SeattleSteps = 0,       # DOWN presses from the first home team that land on Seattle (0: shots only)
    [int]$PageShots = 34,         # team-select shots, one per DOWN press on the home team, for the order check
    [string[]]$Probe = @(),       # dev: team-select inputs to try instead of the paging, a shot after each
    [string]$Tag = ""
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$exePath = (Resolve-Path $Exe).Path
$GameRoot = (Resolve-Path $GameRoot).Path
if (-not $Tag) { $Tag = $(if ($NoMods) { "control-" } else { "mods-" }) + (Get-Date -Format "yyyyMMdd-HHmmss") }
$out = Join-Path $repo "out\mods-check\$Tag"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force $out | Out-Null
$report = Join-Path $out "report.txt"
function Say([string]$s) { Write-Host "[mods] $s"; Add-Content -Path $report -Value $s }

# --- A light game root: the real one's folders as junctions and files as hard links, and our own mods folder.
$game = Join-Path $out "game"
New-Item -ItemType Directory -Force $game | Out-Null
foreach ($e in Get-ChildItem -Force $GameRoot) {
    if ($e.Name -eq "mods" -or ($MusicOverlay -and $e.Name -eq "_mods")) { continue }
    $to = Join-Path $game $e.Name
    if ($e.PSIsContainer) { New-Item -ItemType Junction -Path $to -Target $e.FullName | Out-Null }
    else { New-Item -ItemType HardLink -Path $to -Target $e.FullName | Out-Null }
}
$compiled = Join-Path $GameRoot "_compiled"
if ($MusicOverlay) {
    # Private _mods, never write the manifest through a junction to the source install.
    $overlay = Join-Path $game "_mods"
    New-Item -ItemType Directory -Path (Join-Path $overlay "audio\music") -Force | Out-Null
    $music = @("audio/music/music_samples.sbs", "audio/music/music_samples.sbr", "audio/music/music_musicboxdata.bin")
    foreach ($rel in $music) {
        New-Item -ItemType HardLink -Path (Join-Path $overlay $rel) -Target (Join-Path $compiled $rel) | Out-Null
    }
    Set-Content -Encoding ascii -Path (Join-Path $overlay "modfiles.txt") -Value $music
}
function ModFile([string]$mod, [string]$rel, [string]$from) {
    $to = Join-Path $game "mods\$mod\files\$rel"
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item (Join-Path $compiled $from) $to
}
if (-not $NoMods) {
    # The game's own splash, PRESS START art and Arizona logo, as a mod that restores them would ship them.
    foreach ($r in "rendering\boot\texlib_0.rx2", "rendering\boot\texlib_1.rx2", "rendering\boot\texlib_5.rx2",
                   "rendering\boot\texlib_6.rx2", "fe\ion\game\screens\bootflow\03_pressstart.big",
                   "fe\ion\artassets\pressstart\pressstartlogo.big", "fe\ion\artassets\teamlogos\t22.big") {
        ModFile "rig-mod" $r $r
    }
    # Seattle's crowd: Anaheim's textures (easy to see in a shot), under team 30's names.
    ModFile "rig-mod" "rendering\crowd\team_30_0_cm.rx2" "rendering\crowd\team_0_0_cm.rx2"
    ModFile "rig-mod" "rendering\crowd\team_30_1_cm.rx2" "rendering\crowd\team_0_1_cm.rx2"
    ModFile "rig-mod" "rendering\crowd\prop_team_0_30_cm.rx2" "rendering\crowd\prop_team_0_0_cm.rx2"
    ModFile "rig-mod" "rendering\crowd\prop_team_1_30_cm.rx2" "rendering\crowd\prop_team_1_0_cm.rx2"
    # The patches as shared for Xenia (TU1 addresses), plus one code patch that cannot apply.
    Set-Content -Path (Join-Path $game "mods\rig-mod\454109EC - rig.patch.toml") -Encoding ascii -Value @'
title_name = "NHL Legacy"
title_id = "454109EC"

[[patch]]
    name = "Custom crowds, 32 teams"
    author = "rig"
    is_enabled = true

    [[patch.be32]]
        address = 0x83697264
        value = 0x2F0B0020
    [[patch.be32]]
        address = 0x8369727C
        value = 0x2F0B0020
    [[patch.be32]]
        address = 0x836A197C
        value = 0x2F1F0020

[[patch]]
    name = "Team select sort, 215 teams"
    author = "rig"
    is_enabled = true

    [[patch.be32]]
        address = 0x82AE9F40
        value = 0x2B0B00D7
    [[patch.be32]]
        address = 0x82AE9F4C
        value = 0x2B0A00D7
    [[patch.be32]]
        address = 0x82AE9F54
        value = 0x2B0B00D7
    [[patch.be32]]
        address = 0x82AE9F60
        value = 0x2B0B00D7

[[patch]]
    name = "A code patch RinkSide cannot apply"
    is_enabled = true

    [[patch.be32]]
        address = 0x82500000
        value = 0x60000000

[[patch]]
    name = "Off"
    is_enabled = false

    [[patch.be32]]
        address = 0x82AE9F40
        value = 0x2B0B0001
'@
    New-Item -ItemType Directory -Force (Join-Path $game "mods\rig-mod\patches") | Out-Null
    # A data write with its old value checked: a byte of an unused source path string ("C:\p4\NHL\..." -> "C:\p5").
    Set-Content -Path (Join-Path $game "mods\rig-mod\patches\patches.txt") -Encoding ascii -Value @(
        "# rig data patch", "0x821F5274: 34 -> 35")
    # An off mod (leading '_'): never read.
    New-Item -ItemType Directory -Force (Join-Path $game "mods\_off-mod") | Out-Null
    Set-Content -Path (Join-Path $game "mods\_off-mod\patches.txt") -Encoding ascii -Value "0x821F5275: 5C -> 41"
    Copy-Item -Recurse (Join-Path $game "mods") (Join-Path $out "mods-as-tested")
}

# --- The run: light settings beside the exe, muted, scripted pad, online asked for.
$run = Join-Path $out "run"
New-Item -ItemType Directory -Force (Join-Path $run "user") | Out-Null
Set-Content -Path (Join-Path $run "user\language.txt") -Value "0" -Encoding ascii
$ini = Join-Path (Split-Path $exePath) "nhl_enhancements.ini"
$light = [ordered]@{ display_mode = "0"; fullscreen = "0"; window_width = "640"; window_height = "360"; render_1080p = "0";
    supersampling = "1"; anisotropic = "0"; fxaa = "0"; shadow_filter_linear = "0"; ffx_effect = "bilinear"; fps_cap = "0" }
$iniBackup = Join-Path $out "nhl_enhancements.ini.before"
if (Test-Path $ini) { Copy-Item $ini $iniBackup }   # put back at the end
$lines = @(if (Test-Path $ini) { Get-Content $ini } else { @() })
foreach ($k in $light.Keys) {
    $lines = @($lines | Where-Object { $_ -notmatch "^\s*$k\s*=" }) + "$k=$($light[$k])"
}
Set-Content -Path $ini -Value $lines -Encoding ascii
$pad = Join-Path $run "pad.txt"
$log = Join-Path $out "game.log"
Set-Content -Path $pad -Value ""
. (Join-Path $PSScriptRoot "logscan.ps1")
function Send([string[]]$cmds) {
    for ($try = 1; ; $try++) {
        try { Add-Content -Path $pad -Value ($cmds -join "`r`n"); return }
        catch [System.IO.IOException] { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 100 }
    }
}
function Seen([string]$text) { [bool](LogMatch $log ([regex]::Escape($text))) }
function LastDraws { $m = LogMatch $log "draws/frame=(\d+)" -Last; if ($m) { [int]$m.Groups[1].Value } else { 0 } }

Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exePath } | Stop-Process -Force
$env:NHL_VK_BACKEND = "1"
$env:NHL_VK_WINDOW = "640x360"
$env:NHL_VK_SS = "1"
$env:NHL_FPS_CAP = "60"
$env:NHL_MUTE = "1"
$env:NHL_DEV_PAD = $pad
if ($Offline) { Remove-Item Env:NHL_ONLINE -ErrorAction SilentlyContinue }
else {
    $env:NHL_ONLINE = "1"   # asked for: with mods on it must stay off
    $env:NHL_ONLINE_SERVER = "127.0.0.1"
}
$gameArgs = @("--game_data_root", "`"$game`"", "--user_data_root", "`"$(Join-Path $run 'user')`"",
    "--cache_root", "`"$(Join-Path $run 'cache')`"", "--log_file", "`"$log`"")
$p = Start-Process -FilePath $exePath -WorkingDirectory $run -PassThru -ArgumentList $gameArgs
$p.PriorityClass = "BelowNormal"
Say "game pid $($p.Id), root $game$(if ($NoMods) { ' (control: no mods)' })"
$clock = [Diagnostics.Stopwatch]::StartNew()
function WaitFor([scriptblock]$done, [int]$timeoutSec, [string]$what) {
    $end = $clock.Elapsed.TotalSeconds + $timeoutSec
    while (-not (& $done)) {
        if ($p.HasExited -or $clock.Elapsed.TotalSeconds -gt $end) { Say "stuck: no $what"; return $false }
        Start-Sleep -Milliseconds 500
    }
    return $true
}
# The window as it shows, the overlay included (the dev pad's shots are the game's frame alone): the corner card.
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class ModsWin {
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
function WindowShot([string]$path) {
    $p.Refresh(); $h = $p.MainWindowHandle
    $r = New-Object ModsWin+RECT
    if ($h -eq 0 -or -not [ModsWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [ModsWin]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save($path); $bmp.Dispose()
}
# Splash (before the language picker) and the title.
Send @("wait 1500", "shot 00_splash", "wait 1500", "shot 00_splash2")
WaitFor { (LastDraws) -gt 0 } 60 "first frame" | Out-Null
Start-Sleep -Seconds 3
WindowShot (Join-Path $out "00_window_card.png")
WaitFor { (LastDraws) -ge 55 } 120 "title" | Out-Null
Send @("shot 01_title")
for ($i = 0; $i -lt 25 -and -not $p.HasExited; $i++) {
    Send @("START"); Start-Sleep -Seconds 6
    if ((LastDraws) -ge 85) { break }
}
# First-run prompts, then Play > Play Now, the team select.
Send @("wait 8000", "A", "wait 8000", "A", "wait 8000", "A", "wait 8000", "A", "wait 10000", "A", "wait 8000",
       "shot 02_main_menu", "A", "wait 5000", "A", "wait 8000", "shot 03_teams")
Start-Sleep -Seconds 75
if ($Probe) {
    $k = 0
    $cmds = @()
    foreach ($c in $Probe) { $k++; $cmds += @($c, "wait 1200", ("shot 09_probe_{0:D2}" -f $k)) }
    Send $cmds
    Start-Sleep -Seconds ($Probe.Count * 2 + 5)
    $PageShots = 0
}
# The pad starts on the away team: RIGHT twice puts it on the home team, where UP / DOWN pages that team.
$cmds = @("RIGHT", "wait 800", "RIGHT", "wait 800", "shot 03_home")
for ($i = 1; $i -le $PageShots; $i++) { $cmds += @("DOWN", "wait 900", ("shot 04_page_{0:D2}" -f $i)) }
if ($PageShots -gt 0) {
    Send $cmds
    Start-Sleep -Seconds ([int]($PageShots * 1.2) + 5)
}
if ($SeattleSteps -gt 0) {
    # Back up to Seattle, then on to the match (the pad on a team: no side prompt).
    $back = @()
    for ($i = 0; $i -lt ($PageShots - $SeattleSteps); $i++) { $back += @("UP", "wait 700") }
    Send ($back + @("shot 05_seattle", "A", "wait 12000", "A", "wait 20000", "A",
                    "wait 30000", "START", "wait 15000", "A", "wait 2000", "A", "wait 20000", "shot 06_arena",
                    "wait 8000", "shot 07_arena"))
    WaitFor { Seen "[mods] crowd for team 30" } 240 "Seattle's crowd query" | Out-Null
    WaitFor { Test-Path (Join-Path $run "07_arena.png") } 200 "arena shots" | Out-Null
}
if (-not $p.HasExited) { $p.Kill() }
Start-Sleep -Seconds 1
if (Test-Path $iniBackup) { Copy-Item $iniBackup $ini -Force } else { Remove-Item $ini -ErrorAction SilentlyContinue }
Get-ChildItem $run -Filter "*.png" | Move-Item -Destination $out

# --- Checks.
$fail = @()
function Check([bool]$ok, [string]$what) { Say ("{0}: {1}" -f $(if ($ok) { "PASS" } else { "FAIL" }), $what); if (-not $ok) { $script:fail += $what } }
function Has([string]$text) { [bool](Select-String -Path $log -SimpleMatch $text -Quiet) }
if ($MusicOverlay) {
    Check (Has "3 file(s) the launcher's mods laid in _mods") "launcher music manifest read"
    Check ((Has "local music only") -eq [bool]$NoMods) "only music alone is allowed online"
}
if ($NoMods) {
    Check (-not (Has "[mods] mod '")) "no mod read"
    Check (-not (Has "left to a mod")) "RinkSide's branding drawn"
    if (-not $Offline) { Check (Has "[online] enabled") "online on without gameplay mods" }
    Check (-not (Has "[online] off: mods are on")) "no mods notice"
    if ($SeattleSteps -gt 0) { Check (Has "[mods] crowd for team 30: the generic crowd (998)") "Seattle without textures: the generic crowd" }
} else {
    Check (Has "[mods] mod 'rig-mod' on: files, ") "rig-mod read (files and patches)"
    Check (-not (Has "_off-mod")) "an off mod ('_' folder) not read"
    Check (Has "crowd limit -> 32") "crowd patch (TU1 addresses) taken"
    Check (Has "team order limit -> 215") "team-order patch (TU1 addresses) taken"
    Check (-not (Has "limit -> 1")) "a patch with is_enabled = false skipped"
    Check (Has "82500000 is in the game's code") "unknown code patch refused"
    Check (Has "wrote 1 byte(s) at 821F5274") "data patch written"
    Check (Has "[mods] crowd textures for teams 30") "Seattle's crowd textures found"
    Check (Has "rendering/boot/texlib_0.rx2 left to a mod") "boot splash left to the mod"
    Check (Has "03_pressstart.big left to a mod") "PRESS START title left to the mod"
    if (-not $Offline) {
        Check (Has "[online] off: mods are on") "online off with mods on"
        Check (-not (Has "[online] enabled")) "online never enabled"
    }
    if (Has "[modern-team] Utah:") { Check (Has "Utah: the mod's logo and names") "Utah: the mod's logo and names" }
    else { Say "note: Utah's identity was never asked for in this run" }
    if ($SeattleSteps -gt 0) { Check (Has "[mods] crowd for team 30: its own textures") "Seattle plays with its own crowd" }
}
Say ("RESULT: {0}" -f $(if ($fail) { "FAIL (" + ($fail -join "; ") + ")" } else { "PASS" }))
if ($fail) { exit 1 }
