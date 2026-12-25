# E2E: the post-match EASHL level card (online/client/profile/level_card.h, online/client/ui/nhl_level_card.cpp).
#
# A two-copy online EASHL match (otp_match.ps1) on a fresh PostgreSQL with the Blaze API on, made
# short with test events (shared/diagnostics/test_events.h): a goal by home 2 s into live play and the clock run
# out 4 s in, so the match is over in about three minutes, won 1-0. Then A on each post-game screen.
# The game's own progress screen (ProProgressReportScreen) must be covered by our card, the card must
# get the match's XP from the server, and the next A must take the game on and close the card.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\level_card_test.ps1 [-Out <dir>] [-Exe <build>]
#
# Output: <Out>\summary.txt (PASS/FAIL per check), card_p<N>.png (the window while our card was up),
# native_p<N>.png (the game's own frame under it, the pad's shot), match\ (otp_match's run), logs.
# PASS: on both copies the goal was counted at the same tick; our card was shown over the progress
# screen, counted this game's XP (+N > 0), and closed when A took the game to the post-game menu (no
# seasons progress screen, no "failed to load season data" pop-up: shared/frontend/branding_assets.cpp); the
# capture while the card was up differs from the game's frame under it (the native screen is hidden).
param(
    [string]$Out = "out\e2e\level-card",
    [string]$Exe = "out\build\win-amd64-vk-ffx\nhllegacy.exe",
    [string]$GameRoot = "",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55434,
    [string]$Events = "120:goal:home;240:end"
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $repo $Out }
Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $Out | Out-Null
$summary = Join-Path $Out "summary.txt"
$failed = 0
function Say([string]$s) { $line = "[level-card] $s"; Write-Host $line; Add-Content $summary $line }
function Check([bool]$ok, [string]$what) {
    if (-not $ok) { $script:failed++ }
    Say "$(if ($ok) { 'PASS' } else { 'FAIL' }): $what"
}
if (Get-Process nhllegacy -ErrorAction SilentlyContinue) { throw "a game is running: close it first" }

# PostgreSQL: a fresh cluster, trust auth, database rinkside (Blaze makes its tables).
$pgData = Join-Path $Out "pg"
$connection = "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside"
& (Join-Path $PgBin "initdb.exe") -D $pgData -U postgres -A trust -E UTF8 *> (Join-Path $Out "initdb.log")
if ($LASTEXITCODE) { throw "initdb failed (initdb.log)" }
Start-Process -FilePath (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList @(
    "start", "-D", "`"$pgData`"", "-o", "`"-p $PgPort`"", "-l", "`"$(Join-Path $Out 'pg.log')`"") | Out-Null
$end = (Get-Date).AddSeconds(30)
do {
    Start-Sleep -Milliseconds 500
    & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null
} while ($LASTEXITCODE -and (Get-Date) -lt $end)
if ($LASTEXITCODE) { throw "postgres not ready after 30 s (pg.log)" }
& (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres rinkside
if ($LASTEXITCODE) { throw "createdb failed" }

$match = Join-Path $Out "match"
try {
    $matchArgs = @("-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "otp_match.ps1"),
        "-Out", $match, "-Exe", $Exe, "-Database", $connection, "-BlazeApi", "-ToEnd", "-PeriodMinutes", "1",
        "-Seconds", "240", "-Budget", "560", "-PostGame", "4", "-Picks", "LD,LD", "-Lock", (& "$PSScriptRoot\rig\default_lock.ps1"),
        "-Env", "NHL_APT_TRACE=1,NHL_TEST_EVENTS=$Events")
    if ($GameRoot) { $matchArgs += @("-GameRoot", $GameRoot) }
    & powershell @matchArgs
    Say "otp_match exit $LASTEXITCODE"
} finally {
    & (Join-Path $PgBin "pg_ctl.exe") stop -D $pgData -m fast *> $null
}

function LogTime([string]$line) {
    $m = [regex]::Match($line, "^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\]")
    if ($m.Success) { [datetime]::ParseExact($m.Groups[1].Value.Substring(0, 23), "yyyy-MM-dd HH:mm:ss.fff", $null) } else { $null }
}
$goalTicks = @()
foreach ($n in 1, 2) {
    $log = Join-Path $match "nhllegacy_p$n.log"
    if (-not (Test-Path $log)) { Check $false "Player$n log at $log"; continue }
    $text = Get-Content $log
    $goal = $text | Select-String "\[test-events\] tick (\d+): goal by home counted" | Select-Object -First 1
    Check ([bool]$goal) "Player${n}: the test goal was counted by the game's goal code"
    if ($goal) { $goalTicks += $goal.Matches[0].Groups[1].Value }
    $shown = $text | Select-String "\[level-card\] shown over game/screens/online/ProProgressReportScreen for Player$n" | Select-Object -First 1
    Check ([bool]$shown) "Player${n}: our card shown over the game's progress screen"
    $counted = $text | Select-String "\[level-card\] Player${n}: game \d+ counted after \d+ asks: \+(\d+) XP" | Select-Object -First 1
    Check ($counted -and [int]$counted.Matches[0].Groups[1].Value -gt 0) "Player${n}: the card counted this game's XP ($(if ($counted) { $counted.Line -replace '^.*\[level-card\] ', '' } else { 'no line' }))"
    # The next screen is the pucks award (fcc_AwardedCreditsTickets) when the match gave some, then the menu; else the menu.
    $closed = $text | Select-String "\[level-card\] closed \(screen game/screens/(pause/PauseMenuScreen|cards/fcc_AwardedCreditsTickets)\)" | Select-Object -First 1
    $menu = $text | Select-String "changeMainScreen\(\) \[sScreenId, objContextData\] game/screens/pause/PauseMenuScreen" | Select-Object -Last 1
    Check ($closed -and $menu -and (LogTime $menu.Line) -ge (LogTime $closed.Line).AddMilliseconds(-50)) "Player${n}: A took the game to the post-game menu and closed the card"
    $faded = $text | Select-String "\[level-card\] faded out" | Select-Object -First 1
    Check ([bool]$faded) "Player${n}: the card faded out after it closed"
    $season = $text | Select-String "SeasonalPlayPostGameProgress,undefined|POPUP_SEASONS_DATA_FAILED" | Select-Object -First 1
    Check (-not $season) "Player${n}: no seasons progress screen and no season data pop-up ($(if ($season) { $season.Line.Substring(0, [Math]::Min(160, $season.Line.Length)) } else { 'none' }))"
    # The window capture taken while the card was up, against the game's own frame of the same round.
    if ($shown -and $closed) {
        $from = LogTime $shown.Line; $to = LogTime $closed.Line
        $cap = Get-ChildItem (Join-Path $match "shots") -Filter "p$($n)_win_post_*.png" -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -ge $from.AddSeconds(0.5) -and $_.LastWriteTime -le $to } | Select-Object -First 1
        Check ([bool]$cap) "Player${n}: a window capture while the card was up"
        if ($cap) {
            Copy-Item $cap.FullName (Join-Path $Out "card_p$n.png")
            $i = [regex]::Match($cap.Name, "post_(\d+)").Groups[1].Value
            $native = Join-Path $match "shots\p$($n)_post_$i.png"
            if (Test-Path $native) {
                Copy-Item $native (Join-Path $Out "native_p$n.png")
                Add-Type -AssemblyName System.Drawing
                $a = [Drawing.Bitmap]::FromFile($cap.FullName); $b = [Drawing.Bitmap]::FromFile($native)
                $diff = 0; $count = 0
                for ($y = 0; $y -lt 12; $y++) { for ($x = 0; $x -lt 16; $x++) {
                    $pa = $a.GetPixel([int](($x + 0.5) * $a.Width / 16), [int](($y + 0.5) * $a.Height / 12))
                    $pb = $b.GetPixel([int](($x + 0.5) * $b.Width / 16), [int](($y + 0.5) * $b.Height / 12))
                    $diff += ([math]::Abs($pa.R - $pb.R) + [math]::Abs($pa.G - $pb.G) + [math]::Abs($pa.B - $pb.B)) / 3; $count++ } }
                $a.Dispose(); $b.Dispose()
                $mean = [math]::Round($diff / $count, 1)
                Check ($mean -gt 20) "Player${n}: the capture hides the game's progress screen (mean change $mean over a 16x12 grid, > 20)"
            } else { Check $false "Player${n}: the game's frame $native" }
        }
    }
}
Check ($goalTicks.Count -eq 2 -and $goalTicks[0] -eq $goalTicks[1]) "the goal on the same live tick on both copies ($($goalTicks -join ', '))"
Say "result: $(if ($failed) { "FAIL ($failed)" } else { 'PASS' })"
if ($failed) { exit 1 }
