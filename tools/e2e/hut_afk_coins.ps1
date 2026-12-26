# An AFK Single Player HUT game pays no coins, a played one does (online/client/hut/hut_coins.cpp).
# End to end on this PC: a throwaway PostgreSQL cluster, the local servers and two light copies; each
# makes its HUT club and plays one whole Single Player game (230 s periods) at the same time, as -Cases says:
#   afk     only A now and then, for the intermission screens (as a farmer's auto-clicker)
#   goalie  the same with the position locked to goalie: the AI passes and shoots for the team
#   loop    a macro, locked to goalie: the same moves and presses over and over
#   plays   a clumsy player, locked to goalie: the stick goes towards the puck, late, half the time
#   limit   as plays, by a club with 500 coins left of the day's offline limit (hut-config.yml
#           OfflineCoinsPerDay): every club of the run has them, so not beside plays
# Fails unless limit is told so and paid 500, plays is paid the Completion Award at least and the others show and are paid 0 coins.
# One or two cases a run, a copy each (three ran a 16 GB PC out of memory; one if two do).
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\hut_afk_coins.ps1 -Out <dir> -GameRoot <game> -PgBin <dir> [-Cases afk,plays]
# <Out>\summary.txt: PASS/FAIL per check, the counts behind it; the Game Awards screens and logs beside.
# About 10 minutes: the servers pay only a game of 4 minutes or more.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55447,
    [int]$MatchMinutes = 14,
    [string]$Cases = "goalie,plays"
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
Set-Content $summary "hut_afk_coins.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe"
$failed = 0
$case = @($Cases -split "," | ForEach-Object { $_.Trim() })
if ($case.Count -notin 1, 2 -or @($case | Where-Object { $_ -notin "afk", "goalie", "plays", "loop", "limit" }) -or ($case -contains "limit" -and $case -contains "plays")) { throw "-Cases: one or two of afk, goalie, plays, loop, limit; not plays with limit" }
$copies = @(1..$case.Count)
$names = @{ afk = "AFK"; goalie = "AFK, locked to goalie"; plays = "playing, locked to goalie"; loop = "looped macro"; limit = "playing, 500 coins under the day's limit" }
$who = @{}; foreach ($n in $copies) { $who[$n] = $names[$case[$n - 1]] }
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
# Pad commands for each copy, then a screenshot of all.
function Step([string]$name, [string[]]$keys) {
    foreach ($n in $copies) {
        Remove-Item (Join-Path $ol "p$n\$name.png") -ErrorAction SilentlyContinue
        Send $n (@($keys[($n - 1) % $keys.Count] -split ";" | ForEach-Object { $_.Trim() }) + "shot $name")
    }
    foreach ($n in $copies) {
        $png = Join-Path $ol "p$n\$name.png"
        for ($i = 0; $i -lt 240 -and -not (Test-Path $png); $i++) { Start-Sleep -Milliseconds 500 }
        if (-not (Test-Path $png)) { throw "copy $n took no screenshot at $name" }
        Start-Sleep -Milliseconds 300
        Copy-Item $png (Join-Path $Out "${name}_p$n.png")
    }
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
$pg = Join-Path $Out "pg"
$pgStarted = $false
try {
    if (Test-Path $pg) { throw "$pg exists: give an empty -Out" }
    & (Join-Path $PgBin "initdb.exe") -D $pg -U postgres -A trust -E UTF8 --no-sync *> (Join-Path $Out "initdb.log")
    Start-Process (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList "start -D `"$pg`" -l `"$Out\pg.log`" -o `"-p $PgPort -h 127.0.0.1 -F`""
    $pgStarted = $true
    for ($i = 0; $i -lt 60; $i++) { & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null; if ($LASTEXITCODE -eq 0) { break }; Start-Sleep -Milliseconds 500 }
    & (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres rinkside
    $env:RINKSIDE_SERVERS = "rust"; $env:NHL_TEST_LIGHT = "1"; $env:NHL_MUTE = "1"
    $env:NHL_TEST_PERIOD_SECONDS = "230"   # a copy alone plays 160 s ones in under the 4 minutes a paid game takes
    $env:RINKSIDE_RIG_ARGS = "--window_width 640 --window_height 360 --audio_mute"
    foreach ($n in $copies) { Remove-Item (Join-Path $ol "p$n\nhllegacy_p$n.log") -ErrorAction SilentlyContinue }
    & (Join-Path $PSScriptRoot "online_test.ps1") -Exe $Exe -GameRoot $GameRoot -Count $copies.Count `
        -Database "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside" *> (Join-Path $Out "start.log")
    Start-Sleep 30
    if ($case -contains "limit") {
        # Each new club starts the day with 14,500 of 15,000 paid.
        Set-Content -Encoding ascii (Join-Path $Out "limit.sql") @'
CREATE FUNCTION rig_paid() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN
  INSERT INTO hut_tournaments (user_id, tournament_type, tournament_data)
    VALUES (NEW.user_id, 12, convert_to((extract(epoch FROM now())::bigint / 86400) || ':14500', 'UTF8')) ON CONFLICT DO NOTHING;
  RETURN NEW;
END $$;
CREATE TRIGGER rig_paid AFTER INSERT ON hut_general_info FOR EACH ROW EXECUTE FUNCTION rig_paid();
'@
        & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -v ON_ERROR_STOP=1 -f (Join-Path $Out "limit.sql") *> (Join-Path $Out "limit.log")
        if ($LASTEXITCODE) { throw "limit.sql failed: see limit.log" }
    }

    Step "1_hut" ("START;wait 14000;" + ((1..6 | ForEach-Object { "DOWN;wait 1000" }) -join ";") + ";A;wait 15000")
    Step "2_club" "A;wait 6000;A;wait 3000;UP;wait 500;A;wait 15000"   # name the club, Yes, the starter pack
    Step "3_hub" "A;wait 6000;Y;wait 4000;A;wait 13000"
    Step "4_lines" "A;wait 3500;DOWN;wait 700;DOWN;wait 700;A;wait 10000;Y;wait 2500;START;wait 4000"   # Play Game, Single Player
    Step "5_teams" "A;wait 10000"
    # Jerseys, Starting Lineups (X: Position Lock, goalie first), Game Settings.
    Step "6_lineups" ($case | ForEach-Object { "A;wait 8000;A;wait 9000" + $(if ($_ -ne "afk") { ";X;wait 1500" }) })
    Step "7_match" "A;wait 9000;A;wait 20000"

    foreach ($n in $copies) { if ($case[$n - 1] -in "plays", "limit") { Send $n "stick chase" } }
    # Half a minute of it in one file: a gap between two files is one break in the timing.
    $loop = @(1..10 | ForEach-Object { "LX -32000 700", "RT 150", "LY 32000 450", "RX 32000 250", "LX 32000 600", "A", "LY -32000 500", "wait 300" })
    $over = @{}
    $end = (Get-Date).AddMinutes($MatchMinutes)
    while ($over.Count -lt $copies.Count -and (Get-Date) -lt $end) {
        foreach ($n in $copies) {
            if ($over[$n]) { continue }
            $m = [regex]::Match((LogText $n), "\[hut-coins\] offline game: (\d+) passes tried, (\d+) shots, (\d+) controller actions, .*?: (AFK|macro|played), (-?\d+) coins")
            if ($m.Success) { $over[$n] = $m; WindowShot $n "8_notice"; Send $n "wait 2500", "shot 8_awards"; continue }
            if (-not (Test-Path (Join-Path $ol "p$n\pad.txt"))) {
                Send $n $(if ($case[$n - 1] -eq "loop") { $loop } else { "wait 4000", "A" })
            }
        }
        Start-Sleep 1
    }
    Start-Sleep 6
    $paid = [regex]::Matches((ReadShared $blazeLog), "HUT: (\d+) game awards (-?\d+) coins, (\d+) paid")
    $ids = @{}; foreach ($m in $paid) { $ids[$m.Groups[1].Value] = [int]$m.Groups[3].Value }
    Say "the server paid: $((@($paid | ForEach-Object { $_.Value })) -join '; ')"
    foreach ($n in $copies) {
        $png = Join-Path $ol "p$n\8_awards.png"
        if (Test-Path $png) { Copy-Item $png (Join-Path $Out "8_awards_p$n.png") }
        $m = $over[$n]
        if (-not $m) { Check "copy $n ($($who[$n])): the game ended within $MatchMinutes minutes" $false; continue }
        Say "  copy $n ($($who[$n])): $($m.Value)"
        $coins = [int]$m.Groups[5].Value
        if ($case[$n - 1] -eq "limit") {
            Check "copy $n ($($who[$n])) earns the Completion Award at least ($coins)" ($m.Groups[4].Value -eq "played" -and $coins -ge 1000)
            Check "copy $n is told the limit is reached, and that 500 coins are paid" ((LogText $n) -match "\[match-notice\] Daily offline limit reached - This match paid 500 coins")
        }
        elseif ($case[$n - 1] -eq "plays") { Check "copy $n ($($who[$n])) earns the Completion Award at least ($coins)" ($m.Groups[4].Value -eq "played" -and $coins -ge 1000) }
        else {
            Check "copy $n ($($who[$n])) earns nothing ($coins)" ($m.Groups[4].Value -ne "played" -and $coins -eq 0)
            Check "copy $n is told why" ((LogText $n) -match "\[match-notice\] No coins for this match")
        }
    }
    $values = @($ids.Values | Sort-Object)
    $shown = @($copies | Where-Object { $over[$_] } | ForEach-Object { $c = [int]$over[$_].Groups[5].Value; if ($case[$_ - 1] -eq "limit") { [Math]::Min($c, 500) } else { $c } } | Sort-Object)
    Check "the server paid what the screens show, up to the limit ($($values -join ', '))" ($values.Count -eq $copies.Count -and ($values -join ",") -eq ($shown -join ","))
} catch { $failed++; Say "FAIL $($_.Exception.Message)" } finally {
    foreach ($n in $copies) { Copy-Item (Join-Path $ol "p$n\nhllegacy_p$n.log") $Out -ErrorAction SilentlyContinue }
    Copy-Item $blazeLog $Out -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    if ($pgStarted) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m immediate *> $null }
}
Say $(if ($failed) { "FAILED: $failed" } else { "ALL PASS" })
exit [int]($failed -gt 0)
