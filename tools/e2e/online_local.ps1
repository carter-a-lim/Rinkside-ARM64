# Same-PC native-online test: launches one or two copies of the dev build in the
# game's own EA online mode (NHL_ONLINE, online/client/network/online.h). Copy N gets
# address 127.0.0.(N+1), profile name Player<N>, and its own user-data + cache dirs,
# so both can bind the game's fixed ports and log in as different users. The
# Blaze server (online/blazeserver) must be running on -Server.
# (127.0.0.1 is left out: DirtySock puts 127.0.0.1 on the wire for the remote
# peer, and online/client/network/datagrams.cpp only redirects it on copies that are not 127.0.0.1.)
#
# Usage (from the repo root):
#   powershell -ExecutionPolicy Bypass -File tools\e2e\online_local.ps1 -GameRoot "C:\...\NHL Legacy\game"
#   -Count <1..12>    copies to start (default 2)
#   -Server <ipv4>    Blaze server address (default 127.0.0.1)
#   -Trace <0|1|2>    NHL_ONLINE_TRACE (2 = also per-packet calls)
#   -Tunnel <h:port>  route peer traffic through the match server's game tunnel
#   -Tickets t1,t2    game tickets (/api/game-ticket) of the accounts Player1 / Player2; needed
#                     with -Tunnel: the tunnel forwards peer traffic only for verified tickets
#   -Accounts t1,t2   account sessions (NHL_ACCOUNT_TOKEN) of Player1 / Player2, for the
#                     F1 menu and the global chat on $env:NHL_MATCH_SERVER
#   -Only <N>         start only copy N (e.g. a second copy next to a running first)
#   -Pad <dir>        scripted pads (NHL_DEV_PAD): copy N reads <dir>\pN.txt
#   -DevPad           give each copy a scripted controller (shared/diagnostics/dev_pad.cpp):
#                     out\online-local\p<N>\pad.txt
#   With two copies, only the window in front reads the controller.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-ffx\nhllegacy.exe",
    [ValidateRange(1, 12)][int]$Count = 2,
    [string]$Server = "127.0.0.1",
    [int]$Trace = 1,
    [string]$Tunnel = "",
    [string]$Tickets = "",
    [string]$Accounts = "",
    [int]$Only = 0,
    [string]$Pad = "",
    [switch]$DevPad
)
if (-not $env:NHL_MUTE) { $env:NHL_MUTE = "1" }   # test copies stay silent (NHL_MUTE=0 to hear them)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$exePath = Join-Path $repo $Exe
if (-not (Test-Path $exePath)) { throw "dev build not found: $exePath (run tools\build\_game_ffx_build.bat)" }
if ($Tunnel -and -not $Tickets) {
    Write-Warning "-Tunnel without -Tickets: the tunnel forwards peer traffic only for endpoints whose ticket verified, so the copies will not reach each other (tools\e2e\online_test.ps1 -Tunnel fetches tickets)"
}
$runRoot = Join-Path $repo "out\online-local"

Remove-Item Env:NHL_NETPLAY -ErrorAction SilentlyContinue
# NHL_TEST_LIGHT=1 (the rigs set it): copies that cost the PC less: small windows (640x360,
# never fullscreen), the lowest internal resolution (1x, the game's own 1280x720), no shadow
# softening, and below normal priority so the desktop stays responsive.
$light = $env:NHL_TEST_LIGHT -eq "1"
if ($light) {
    $env:NHL_VK_FULLSCREEN = "0"
    $env:NHL_VK_WINDOW = "640x360"
    # The guest's video mode follows the window but is at least 640x480: 4:3, which squeezed the
    # picture and put every overlay beside what it belongs to. As a full HD window's.
    # Once: a rig that starts copies twice in one session would pass them twice, and the game then
    # drops its whole command line (no game folder, the real save folder).
    if ($env:RINKSIDE_RIG_ARGS -notmatch "--video_mode_width") {
        $env:RINKSIDE_RIG_ARGS = "$env:RINKSIDE_RIG_ARGS --video_mode_width 1920 --video_mode_height 1080".Trim()
    }
    $env:NHL_VK_SS = "1"
    $env:NHL_VK_SHADOW_FILTER = "0"
    $env:NHL_VK_SHADOW_BLUR = "0"
}
$games = @{}
for ($i = 1; $i -le $Count; $i++) {
    if ($Only -and $i -ne $Only) { continue }
    $dir = Join-Path $runRoot "p$i"
    New-Item -ItemType Directory -Force (Join-Path $dir "user"), (Join-Path $dir "cache") | Out-Null
    $env:NHL_VK_BACKEND = "1"
    $env:NHL_ONLINE = "1"
    $env:NHL_ONLINE_SERVER = $Server
    $env:NHL_ONLINE_IP = "127.0.0.$($i + 1)"
    $env:NHL_ONLINE_TRACE = "$Trace"
    $env:NHL_ONLINE_TUNNEL = $Tunnel
    $env:NHL_PROFILE_NAME = "Player$i"
    $env:NHL_ONLINE_TICKET = if ($Tickets) { ($Tickets -split ",")[$i - 1] } else { "" }
    $env:NHL_ACCOUNT_TOKEN = if ($Accounts) { ($Accounts -split ",")[$i - 1] } else { "" }
    $env:NHL_INPUT_FOCUS = if ($Count -gt 1 -and -not $Pad) { "1" } else { "0" }
    if ($Pad) {
        $env:NHL_DEV_PAD = Join-Path $Pad "p$i.txt"
    } elseif ($DevPad) {
        $env:NHL_DEV_PAD = Join-Path $dir "pad.txt"
        Set-Content -Encoding ascii $env:NHL_DEV_PAD ""
    } else {
        Remove-Item Env:NHL_DEV_PAD -ErrorAction SilentlyContinue
    }
    # NHL_TEST_P<N>_ENV="K=V,K2=V2": extra environment for copy N only (e.g. one copy on a
    # different log2f, NHL_TEST_LOG2=crt), set for its start and removed after.
    $extra = @(([Environment]::GetEnvironmentVariable("NHL_TEST_P$($i)_ENV") -split ",") | Where-Object { $_ -match "=" })
    $saved = @{}
    foreach ($kv in $extra) {
        $k, $v = $kv -split "=", 2
        $saved[$k] = [Environment]::GetEnvironmentVariable($k)
        [Environment]::SetEnvironmentVariable($k, $v)
    }
    # NHL_TEST_P<N>_EXE=<path relative to the repo>: copy N runs that build instead (two builds in
    # one match must stay in step).
    $copyExe = [Environment]::GetEnvironmentVariable("NHL_TEST_P$($i)_EXE")
    $copyExe = if ($copyExe) { Join-Path $repo $copyExe } else { $exePath }
    if (-not (Test-Path $copyExe)) { throw "build of copy $i not found: $copyExe" }
    # NHL_TEST_P<N>_GAME=<dir>: copy N reads its game files there (e.g. with Enhanced graphics on).
    $copyGame = [Environment]::GetEnvironmentVariable("NHL_TEST_P$($i)_GAME")
    if (-not $copyGame) { $copyGame = $GameRoot }
    if (-not (Test-Path $copyGame)) { throw "game files of copy $i not found: $copyGame" }
    # $env:RINKSIDE_RIG_ARGS: extra settings for every copy, space-separated (e.g. a small window
    # and no sound for long unattended runs: "--window_width 640 --window_height 360 --audio_mute");
    # $env:RINKSIDE_RIG_LOW_PRIORITY=1 starts the copies below normal priority.
    $rigArgs = if ($env:RINKSIDE_RIG_ARGS) { @($env:RINKSIDE_RIG_ARGS -split '\s+' | Where-Object { $_ }) } else { @() }
    $game = Start-Process -FilePath $copyExe -WorkingDirectory $dir -PassThru -ArgumentList (@(
        "--game_data_root", "`"$copyGame`"",
        "--user_data_root", "`"$(Join-Path $dir 'user')`"",
        "--cache_root", "`"$(Join-Path $dir 'cache')`"",
        "--log_file", "`"$(Join-Path $dir "nhllegacy_p$i.log")`""
    ) + $rigArgs)
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
    if ($light -or $env:RINKSIDE_RIG_LOW_PRIORITY -eq "1") { try { $game.PriorityClass = "BelowNormal" } catch { } }
    $games[$i] = $game
    Write-Host "[online-local] started Player$i at 127.0.0.$($i + 1) (cwd $dir, $copyExe)"
    # Optional low-resource rig setting: avoid starting every renderer at once.
    if ($light -and $i -lt $Count -and $env:NHL_TEST_START_DELAY_MS) {
        Start-Sleep -Milliseconds ([Math]::Min(10000, [Math]::Max(0, [int]$env:NHL_TEST_START_DELAY_MS)))
    }
}
# Light copies: the small windows side by side, none covering another (a covered window's
# presents stall: such copies fell to 1-2 fps in a match while the uncovered one ran at 40+).
if ($light -and $games.Count) {
    Add-Type @"
using System; using System.Runtime.InteropServices;
public static class RsTile {
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int ht, uint flags);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
    $placed = @{}
    $end = (Get-Date).AddSeconds(40)
    while ($placed.Count -lt $games.Count -and (Get-Date) -lt $end) {
        foreach ($i in @($games.Keys)) {
            if ($placed[$i]) { continue }
            $p = $games[$i]; $p.Refresh()
            if ($p.HasExited) { $placed[$i] = $true; continue }
            if ($p.MainWindowHandle -ne 0) {
                # SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
                $r = New-Object RsTile+RECT
                $w = if ([RsTile]::GetWindowRect($p.MainWindowHandle, [ref]$r)) { $r.R - $r.L } else { 660 }
                $h = if ($r.B -gt $r.T) { $r.B - $r.T } else { 400 }
                $columns = if ($Count -gt 2) { 2 } else { $Count }
                $column = ($i - 1) % $columns; $row = [Math]::Floor(($i - 1) / $columns)
                [RsTile]::SetWindowPos($p.MainWindowHandle, [IntPtr]::Zero, 8 + $column * ($w + 8), 40 + $row * ($h + 8), 0, 0, 0x15) | Out-Null
                $placed[$i] = $true
            }
        }
        Start-Sleep -Milliseconds 500
    }
}
Write-Host "Logs land in $runRoot\p<N>\nhllegacy_p<N>.log"
