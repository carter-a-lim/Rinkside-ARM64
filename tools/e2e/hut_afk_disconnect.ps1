# A player away from the controller in an online HUT match is taken out of it, with a loss and no coins
# (online/client/hut/hut_afk.cpp, online/rust/crates/blazeserver/src/components/hut_afk.rs). End to end on this PC:
# a throwaway PostgreSQL cluster, the local servers and two light copies; each makes its HUT club, both go to HUT
# Online Seasons and are matched. In play Player1 lets go of the controller and Player2 plays.
# Fails unless Player1 is warned and taken out, loses the match in the club record and the season, and is paid nothing;
# and unless Player2 stays in, is told, and never warned.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\hut_afk_disconnect.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>
# -AfkSeconds: the idle limit (players have 120). Over 240 the match is long enough to pay Player2 too, which is then checked.
# <Out>\summary.txt: PASS/FAIL per check; screenshots and logs beside. About 5 minutes.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55449,
    [ValidateRange(20, 600)][int]$AfkSeconds = 30
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ol = Join-Path $repo "out\online-local"
$blazeLog = Join-Path $repo "out\online-test\blaze\blaze.log"
$other = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -notlike "$repo\*" })
if ($other) { throw "a game is open ($($other[0].Path)): close it first" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$summary = Join-Path $Out "summary.txt"
Set-Content $summary "hut_afk_disconnect.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe, limit $AfkSeconds s"
$failed = 0
function Say([string]$s) { Write-Host $s; Add-Content $summary $s }
function Check([string]$what, $pass) { if (-not $pass) { $script:failed++ }; Say ("{0} {1}" -f $(if ($pass) { "PASS" } else { "FAIL" }), $what) }
function ReadShared([string]$path) {
    if (-not (Test-Path $path)) { return "" }
    $fs = [IO.File]::Open($path, "Open", "Read", "ReadWrite, Delete")
    try { (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() }
}
function LogText([int]$n) { ReadShared (Join-Path $ol "p$n\nhllegacy_p$n.log") }
function Send([int]$n, [string[]]$cmds) {
    Set-Content -Encoding ascii (Join-Path $ol "p$n\pad.tmp") $cmds
    # The game may take pad.txt away at the very same moment: try again.
    for ($try = 1; ; $try++) {
        try { Move-Item -Force (Join-Path $ol "p$n\pad.tmp") (Join-Path $ol "p$n\pad.txt"); return }
        catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 100 }
    }
}
# The same pad commands to both copies (or one each), then a screenshot of both.
function Step([string]$name, [string]$one, [string]$two = $one) {
    foreach ($n in 1, 2) {
        Remove-Item (Join-Path $ol "p$n\$name.png") -ErrorAction SilentlyContinue
        Send $n (@($(if ($n -eq 1) { $one } else { $two }) -split ";" | ForEach-Object { $_.Trim() }) + "shot $name")
    }
    foreach ($n in 1, 2) {
        $png = Join-Path $ol "p$n\$name.png"
        for ($i = 0; $i -lt 200 -and -not (Test-Path $png); $i++) { Start-Sleep -Milliseconds 500 }
        if (-not (Test-Path $png)) { throw "copy $n took no screenshot at $name" }
        Start-Sleep -Milliseconds 300
        Copy-Item $png (Join-Path $Out "${name}_p$n.png")
    }
}
function WaitLog([scriptblock]$text, [string]$pattern, [int]$seconds) {
    for ($i = 0; $i -lt $seconds; $i++) { if ((& $text) -match $pattern) { return $true }; Start-Sleep 1 }
    return $false
}
# The window as the player sees it: the pad's "shot" leaves out what RinkSide draws over the game.
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class RsWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[RsWin]::SetProcessDPIAware() | Out-Null
function WindowShot([int]$n, [string]$name) {
    $p = Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*online-local\p$n\user*" } | Select-Object -First 1
    if (-not $p) { return }
    $h = (Get-Process -Id $p.ProcessId).MainWindowHandle
    $r = New-Object RsWin+RECT
    if (-not [RsWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc()
    [RsWin]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose()
    $bmp.Save((Join-Path $Out "${name}_p$n.png")); $bmp.Dispose()
}
function Sql([string]$sql) {
    $o = $sql | & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -v ON_ERROR_STOP=1 -tA -q
    if ($LASTEXITCODE) { throw "psql failed" }
    @($o)
}
# A club's coins, wins, losses (hut_general_info stats 8 and 9) and season record.
function Club([string]$name) {
    $v = "$(Sql "SELECT concat_ws('|', g.pucks, g.stats[9], g.stats[10], (SELECT config_value FROM user_settings s WHERE s.user_id = g.user_id AND config_key = 'HutSeason')) FROM hut_general_info g WHERE g.user_id = $($ids[$name])")" -split "\|", 4
    $season = if ($v[3]) { $v[3] | ConvertFrom-Json } else { $null }
    [pscustomobject]@{ Coins = [int]$v[0]; Wins = [int]$v[1]; Losses = [int]$v[2]; SeasonWins = [int]$season.Wins; SeasonLosses = [int]$season.Losses }
}
$ids = @{}
$pg = Join-Path $Out "pg"
$pgStarted = $false
try {
    if (Test-Path $pg) { throw "$pg exists: give an empty -Out" }
    & (Join-Path $PgBin "initdb.exe") -D $pg -U postgres -A trust -E UTF8 --no-sync *> (Join-Path $Out "initdb.log")
    Start-Process (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList "start -D `"$pg`" -l `"$Out\pg.log`" -o `"-p $PgPort -h 127.0.0.1 -F`""
    $pgStarted = $true
    for ($i = 0; $i -lt 60; $i++) { & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null; if ($LASTEXITCODE -eq 0) { break }; Start-Sleep -Milliseconds 500 }
    & (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres rinkside
    $env:RINKSIDE_SERVERS = "rust"; $env:NHL_TEST_LIGHT = "1"; $env:NHL_MUTE = "1"; $env:NHL_HUT_AFK_SECONDS = "$AfkSeconds"
    $env:RINKSIDE_RIG_ARGS = "--window_width 640 --window_height 360 --audio_mute"
    Remove-Item (Join-Path $ol "p[12]\nhllegacy_p*.log") -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") -Exe $Exe -GameRoot $GameRoot -Count 2 -Otp -VersusRelay `
        -Database "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside" *> (Join-Path $Out "start.log")
    Start-Sleep 25
    # PRESS START, the main menu, HOCKEY ULTIMATE TEAM (six down); name the club, Yes, the starter pack.
    Step "1_main" "START;wait 14000"
    Step "2_hut" ((1..6 | ForEach-Object { "DOWN;wait 1000" }) + "A;wait 14000" -join ";")
    Step "3_club" "A;wait 6000;A;wait 3000;UP;wait 500;A;wait 15000"
    if ("$(Sql 'SELECT count(*) FROM hut_squad_info')" -ne "2") { throw "the two clubs were not made (3_club_p1.png)" }
    # New Items' arena made active, the hub; Play Game, Online Seasons, Play Game, the lines, Advance.
    Step "4_hub" "A;wait 6000;Y;wait 4000;A;wait 13000"
    Step "5_lines" "A;wait 3500;A;wait 9000;A;wait 7000;Y;wait 2500;START;wait 3000"
    Step "6_matched" "A;wait 15000"
    Step "7_sides" "RIGHT;wait 3000" "LEFT;wait 3000"
    Step "8_start" "A;wait 3000;A;wait 3000;A;wait 12000"
    # Select Jerseys and the lines take one A each, but not while the other's is under way.
    for ($i = 0; $i -lt 50 -and ((LogText 1) -notmatch "HUT game start: online" -or (LogText 2) -notmatch "HUT game start: online"); $i++) { Send (1 + $i % 2) "A"; Start-Sleep 3 }
    foreach ($n in 1, 2) { if ((LogText $n) -notmatch "HUT game start: online") { throw "copy ${n}: no online HUT game (8_start_p$n.png)" } }
    Say "in the match"
    foreach ($n in 1, 2) {
        $ids["$n"] = "$(Sql "SELECT blaze_id FROM known_users WHERE name = 'Player$n'")"
        if (-not $ids["$n"]) { throw "Player$n is not in known_users" }
    }
    $before = @{ 1 = (Club "1"); 2 = (Club "2") }
    Send 1 "A"; Send 2 "A", "wait 1000", "stick chase"
    Check "Player1 is warned" (WaitLog { LogText 1 } "\[match-notice\] Are you still there" ($AfkSeconds + 180))
    WindowShot 1 "9_warned"
    Check "Player1 is taken out" (WaitLog { LogText 1 } "\[hut-afk\] server: out" ($AfkSeconds + 60))
    Start-Sleep 4
    foreach ($n in 1, 2) { WindowShot $n "10_out" }
    Check "Player2 is told" ((LogText 2) -match "\[match-notice\] Opponent removed")
    Check "Player2, who plays, is never warned" ((LogText 2) -notmatch "Are you still there")
    # The end screens of both, then what the server counted.
    foreach ($k in 1..6) { Start-Sleep 7; foreach ($n in 1, 2) { WindowShot $n "11_after$k" }; foreach ($n in 1, 2) { Send $n "A" } }
    Start-Sleep 8
    $after = @{ 1 = (Club "1"); 2 = (Club "2") }
    foreach ($n in 1, 2) { Say "  Player${n}: $($before[$n]) -> $($after[$n])" }
    Say "the server: $(([regex]::Matches((ReadShared $blazeLog), 'HUT: \d+ (?:game ended|game awards)[^\r\n]*|HUT season: [^\r\n]*|HutAfk[^\r\n]*') | ForEach-Object { $_.Value }) -join '; ')"
    $away = [regex]::Match((ReadShared $blazeLog), "game \d+: (\S+) was away from the controller").Groups[1].Value
    Check "the server took out Player1 ($away)" ($away -eq "Player1")
    Check "Player1 has one more loss, once" ($after[1].Losses -eq $before[1].Losses + 1 -and $after[1].Wins -eq $before[1].Wins)
    Check "Player1's season has the loss" ($after[1].SeasonLosses -eq $before[1].SeasonLosses + 1)
    Check "Player1 is paid nothing" ($after[1].Coins -eq $before[1].Coins)
    Check "Player2 has one more win, and no loss" ($after[2].Wins -eq $before[2].Wins + 1 -and $after[2].Losses -eq $before[2].Losses)
    Check "Player2's season has the win" ($after[2].SeasonWins -eq $before[2].SeasonWins + 1)
    if ($AfkSeconds -gt 240) { Check "Player2 is paid" ($after[2].Coins -gt $before[2].Coins) }
    foreach ($n in 1, 2) { Check "copy $n still runs" (@(Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*online-local\p$n\user*" }).Count -eq 1) }
} catch { $failed++; Say "FAIL $($_.Exception.Message)" } finally {
    foreach ($n in 1, 2) { Copy-Item (Join-Path $ol "p$n\nhllegacy_p$n.log") $Out -ErrorAction SilentlyContinue }
    Copy-Item $blazeLog $Out -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    if ($pgStarted) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m immediate *> $null }
    Remove-Item Env:NHL_HUT_AFK_SECONDS -ErrorAction SilentlyContinue
}
Say $(if ($failed) { "FAILED: $failed" } else { "ALL PASS" })
exit [int]($failed -gt 0)
