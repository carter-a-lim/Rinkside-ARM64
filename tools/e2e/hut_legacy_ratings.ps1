# Legacy cards play with the shipped game's ratings, on both consoles of an online HUT game
# (online/client/hut/hut_legacy.cpp). End to end on this PC:
#   1. a throwaway PostgreSQL cluster, the local servers and two light copies; each makes its HUT club
#   2. two skaters and the starting goalie of each club become Legacy cards (in the database); the copies restart
#   3. both go to HUT Online Seasons, are matched and play
# Fails unless BOTH copies give all six players their original ratings, the same numbers, and the game is still
# in step after -PlaySeconds.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\hut_legacy_ratings.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>
# -Watch: a third copy, whose player has no HUT club, presses Spectate once the match plays; it must have the same two
# teams as the players' copies and stay in step with them.
# <Out>\summary.txt: PASS/FAIL per check; screenshots and both games' logs beside. About 5 minutes.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55441,
    [int]$PlaySeconds = 60,
    [switch]$Watch
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ol = Join-Path $repo "out\online-local"
$other = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -notlike "$repo\*" })
if ($other) { throw "a game is open ($($other[0].Path)): close it first" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$summary = Join-Path $Out "summary.txt"
Set-Content $summary "hut_legacy_ratings.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe"
$failed = 0
function Say([string]$s) { Write-Host $s; Add-Content $summary $s }
function Check([string]$what, $pass) { if (-not $pass) { $script:failed++ }; Say ("{0} {1}" -f $(if ($pass) { "PASS" } else { "FAIL" }), $what) }
function LogText([int]$n) { ReadShared (Join-Path $ol "p$n\nhllegacy_p$n.log") }
function ReadShared([string]$path) {
    $fs = [IO.File]::Open($path, "Open", "Read", "ReadWrite, Delete")
    try { (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() }
}
# The same pad commands to both copies (or one each), then a screenshot of both.
function Step([string]$name, [string]$one, [string]$two = $one) {
    foreach ($n in 1, 2) {
        Remove-Item (Join-Path $ol "p$n\$name.png") -ErrorAction SilentlyContinue
        $cmds = @($(if ($n -eq 1) { $one } else { $two }) -split ";" | ForEach-Object { $_.Trim() }) + "shot $name"
        Set-Content -Encoding ascii (Join-Path $ol "p$n\pad.tmp") $cmds
        Move-Item -Force (Join-Path $ol "p$n\pad.tmp") (Join-Path $ol "p$n\pad.txt")
    }
    foreach ($n in 1, 2) {
        $png = Join-Path $ol "p$n\$name.png"
        for ($i = 0; $i -lt 200 -and -not (Test-Path $png); $i++) { Start-Sleep -Milliseconds 500 }
        if (-not (Test-Path $png)) { throw "copy $n took no screenshot at $name" }
        Start-Sleep -Milliseconds 300
        Copy-Item $png (Join-Path $Out "${name}_p$n.png")
    }
}
function Sql([string]$sql) {
    $o = $sql | & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -v ON_ERROR_STOP=1 -tA -q
    if ($LASTEXITCODE) { throw "psql failed" }
    @($o)
}
# A line of the pad of the watching copy, and its picture.
function Third([string]$name, [string]$keys) {
    Set-Content -Encoding ascii (Join-Path $ol "p3\pad.tmp") (@($keys -split ";" | ForEach-Object { $_.Trim() }) + "shot $name")
    Move-Item -Force (Join-Path $ol "p3\pad.tmp") (Join-Path $ol "p3\pad.txt")
    $png = Join-Path $ol "p3\$name.png"
    for ($i = 0; $i -lt 240 -and -not (Test-Path $png); $i++) { Start-Sleep -Milliseconds 500 }
    Start-Sleep -Milliseconds 300
    Copy-Item $png (Join-Path $Out "${name}_p3.png")
}
# Player3 presses Spectate, as the launcher does.
function Press-Spectate {
    $api = "http://127.0.0.1:8470/api"
    $game = [regex]::Match((ReadShared (Join-Path $repo "out\online-test\blaze\blaze.log")), "game (\d+): play started").Groups[1].Value
    if (-not $game) { $game = [regex]::Match((LogText 1), "\[match-teams\] game id (\d+)").Groups[1].Value }
    $token = (Invoke-RestMethod "$api/login" -Method Post -ContentType "application/json" -TimeoutSec 10 -Body (@{ username = "Player3"; password = "online-test" } | ConvertTo-Json)).token
    $a = Invoke-RestMethod "$api/spectate" -Method Post -ContentType "application/json" -TimeoutSec 15 -Headers @{ Authorization = "Bearer $token" } -Body (@{ gameId = $game } | ConvertTo-Json)
    Say "Player3 pressed Spectate on game $game ($($a.status))"
}
function Start-Rig([switch]$Keep) {
    Remove-Item (Join-Path $ol "p3\*.png"), (Join-Path $ol "p[123]\nhllegacy_p*.log") -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") -Keep:$Keep -Exe $Exe -GameRoot $GameRoot -Count $(if ($Watch -and $Keep) { 3 } else { 2 }) -BlazeApi:$Watch -Otp:$Watch -VersusRelay:$Watch `
        -Database "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside" *> (Join-Path $Out "start.log")
    Start-Sleep 25
    # PRESS START, the main menu, HOCKEY ULTIMATE TEAM (six down).
    Step "1_main" "START;wait 14000"
    Step "2_hut" ((1..6 | ForEach-Object { "DOWN;wait 1000" }) + "A;wait 14000" -join ";")
}
$swap = @"
WITH slots AS (
  SELECT s.user_id, p.card, CASE WHEN h.preferred_position_id=5 THEN 5 WHEN h.preferred_position_id IN (3,4) THEN 3 ELSE 0 END kind,
    row_number() OVER (PARTITION BY s.user_id, CASE WHEN h.preferred_position_id=5 THEN 5 WHEN h.preferred_position_id IN (3,4) THEN 3 ELSE 0 END ORDER BY p.i) n,
    dense_rank() OVER (ORDER BY s.user_id) club
  FROM hut_squad_info s, unnest(s.players) WITH ORDINALITY p(card,i) JOIN hut_cards h ON h.card_id=p.card WHERE p.i<=20),
pick(club,kind,last) AS (VALUES (1,0,'Crosby'),(1,3,'Weber'),(1,5,'Roy'),(2,0,'Gretzky'),(2,3,'Couture'),(2,5,'Vasilevskiy')),
new AS (SELECT s.card, f.* FROM pick k JOIN slots s ON s.club=k.club AND s.n=1 AND s.kind=k.kind
  JOIN LATERAL (SELECT * FROM fcc_playercards f WHERE f.lastname=k.last AND f.legacy=1 AND (f.preferredposition=5)=(k.kind=5)
    ORDER BY rating DESC, carddbid LIMIT 1) f ON true)
UPDATE hut_cards h SET db_id=n.carddbid, rating=n.rating, preferred_position_id=n.preferredposition, attributes[1]=n.attribute1,
  attributes[2]=n.attribute2, attributes[3]=n.attribute3, attributes[4]=n.attribute4, attributes[5]=n.attribute5
FROM new n WHERE h.card_id=n.card RETURNING (h.db_id & 16777215) || ' ' || n.lastname || ' ' || h.rating;
"@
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
    $env:RINKSIDE_RIG_ARGS = "--window_width 640 --window_height 360 --audio_mute"

    Start-Rig
    Step "3_club" "A;wait 6000;A;wait 3000;UP;wait 500;A;wait 14000"   # name the club, Yes, the starter pack
    if ("$(Sql 'SELECT count(*) FROM hut_squad_info')" -ne "2") { throw "the two clubs were not made (3_club_p1.png)" }
    $players = Sql $swap
    Say "Legacy cards: $($players -join ', ')"
    if ($players.Count -ne 6) { throw "want 6 Legacy cards in the lineups" }

    Start-Rig -Keep
    # New Items' arena made active (Y: the tip a new profile gets), the hub; Play Game, Online Seasons, Play Game, the lines (Y: their tip), Advance.
    Step "4_hub" "A;wait 6000;Y;wait 4000;A;wait 13000"
    Step "5_lines" "A;wait 3500;A;wait 9000;A;wait 7000;Y;wait 2500;START;wait 3000"
    Step "6_matched" "A;wait 15000"
    Step "7_sides" "RIGHT;wait 3000" "LEFT;wait 3000"
    Step "8_start" "A;wait 3000;A;wait 3000;A;wait 12000"
    if ($Watch) {
        # Select Jerseys and the lines take one A each, but not while the other's is under way.
        for ($i = 0; $i -lt 50 -and ((LogText 1) -notmatch "\[match-teams\]" -or (LogText 2) -notmatch "\[match-teams\]"); $i++) {
            $n = 1 + $i % 2
            Set-Content -Encoding ascii (Join-Path $ol "p$n\pad.tmp") "A"
            Move-Item -Force (Join-Path $ol "p$n\pad.tmp") (Join-Path $ol "p$n\pad.txt")
            Start-Sleep 3
        }
        Third "w0_menu" "START;wait 9000"
        Press-Spectate
    }
    # Watched: real play (draws, skating, checks, passes, shots), as a still match stays in step whatever differs.
    $one = "A;wait $($PlaySeconds * 1000)"; $two = $one
    if ($Watch) {
        $rounds = 1..[int]($PlaySeconds / 5)
        $one = "A;" + (($rounds | ForEach-Object { "RY -32000 150;LY 32000 2500;RY 32000 150;A;wait 2000" }) -join ";")
        $two = "A;" + (($rounds | ForEach-Object { "RY -32000 150;LX -32000 1500;LY 32000 1500;RT 300;A;wait 1500" }) -join ";")
    }
    Step "9_play" $one $two
    if ($Watch) {
        Third "w1_match" "wait 500"
        $t = LogText 3
        $teams = foreach ($n in 1, 2, 3) { [regex]::Match((LogText $n), "\[match-teams\] .*team data ([0-9a-f ]+)").Groups[1].Value }
        Check "the spectator has the players' two teams ($($teams -join ' | '))" ($teams[0] -and $teams[0] -eq $teams[1] -and $teams[0] -eq $teams[2])
        Check "the spectator caught up with play" ($t -match "\[observer\] caught up")
        $split = [regex]::Matches($t, "\[observer\] sync mismatch.*")
        $own = [regex]::Matches($t, "\[observer\] self-check: (\d+) records compared")
        $own = if ($own.Count) { [int]$own[$own.Count - 1].Groups[1].Value } else { 0 }
        Check "the spectator is in step ($($split.Count) mismatches, over $own compared)" ($split.Count -eq 0 -and $own -gt 0)
        # The match's chat, both ways; the players see that the line comes from a spectator.
        Set-Content -Encoding ascii (Join-Path $ol "p1\pad.tmp") "say hello there"
        Move-Item -Force (Join-Path $ol "p1\pad.tmp") (Join-Path $ol "p1\pad.txt")
        Third "w2_chat" "wait 2000;say good game;wait 2000"
        foreach ($n in 1, 2) { Check "player $n reads the spectator's line, marked so" ((LogText $n) -match "\[chat\] line from \(Spectator\) Player3 ") }
        Check "the spectator reads the players' chat" ((LogText 3) -match "\[chat\] line from Player1 ")
    }

    $want = @($players | ForEach-Object { ($_ -split " ")[0] } | Sort-Object)
    $got = @{}
    foreach ($n in 1, 2) {
        $got[$n] = @([regex]::Matches((LogText $n), "Legacy player (\d+) plays with his original ratings \(mean [\d.]+, the roster's [\d.]+\)") |
            ForEach-Object { $_.Value } | Sort-Object -Unique)
        $got[$n] | ForEach-Object { Say "  copy ${n}: $_" }
        $ids = @($got[$n] | ForEach-Object { ($_ -split " ")[2] } | Sort-Object -Unique)
        Check "copy $n gives all six Legacy players their original ratings" (-not (Compare-Object $want $ids))
    }
    Check "both copies use the same numbers" ($got[1].Count -and ($got[1] -join "|") -eq ($got[2] -join "|"))
    # One of the two copies compares its state with the other's (sync_vote.cpp).
    $compared = 0; $bad = 0
    foreach ($n in 1, 2) {
        $t = LogText $n
        $m = [regex]::Matches($t, "\[sync-check\] (\d+) records compared, (\d+) differed")
        if ($m.Count) { $compared += [int]$m[$m.Count - 1].Groups[1].Value; $bad += [int]$m[$m.Count - 1].Groups[2].Value }
        if ($t -match "out of step") { $bad++ }
        if ($t -notmatch "HUT game start: online") { $bad++; Say "  copy ${n}: no online HUT game" }
    }
    Check "the copies are in step: $compared records compared, $bad differed" ($compared -gt 0 -and $bad -eq 0)
} catch { $failed++; Say "FAIL $($_.Exception.Message)" } finally {
    foreach ($n in 1, 2, 3) { Copy-Item (Join-Path $ol "p$n\nhllegacy_p$n.log") $Out -ErrorAction SilentlyContinue }
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    if ($pgStarted) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m immediate *> $null }
}
Say $(if ($failed) { "FAILED: $failed" } else { "ALL PASS" })
exit [int]($failed -gt 0)
