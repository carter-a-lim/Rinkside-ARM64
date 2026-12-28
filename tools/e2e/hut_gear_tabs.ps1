# HUT's gear tabs and Equip Best Team in the game (online/client/hut/hut_collection_assets.inc, hut_lineup_assets.inc,
# online/rust/crates/blazeserver/src/hut/best.rs). What could fail, each a check below:
#   - a tab is missing, empty, or hangs the menu                     -> the later steps' requests never reach the server
#   - My Collection's Logos / Jerseys tab does not equip a card      -> the active logo / jersey in the database
#   - a My Team page (Home Jersey, Away Jersey, Logos, Arena) does not -> that item in the database, and only that one
#   - Equip Best Team leaves a better player or coach out            -> the saved squad, after the game's own line building
#   - it equips a card the club does not own (another club has better)  -> the owner of every card in the squad
#   - it changes the jerseys, logo or arena                          -> their cards before and after
#   - the game cannot use a reply, or the server refuses a request   -> the game's log and process, Blaze's error log
# A throwaway PostgreSQL cluster, the local Rust servers and one light copy, whose new club is given gear and players.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\hut_gear_tabs.ps1 -Out <empty dir> -GameRoot <game> -PgBin <dir>
# <Out>\summary.txt: PASS/FAIL per check; a picture of every step and the logs beside. About 5 minutes.
# -Hold: stops with the copy at HUT's hub and everything running, to look around by hand (pad.txt); -Drop ends it.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-ffx\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55447,
    [switch]$Hold,
    [switch]$Drop
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$copy = Join-Path $repo "out\online-local\p1"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$pg = Join-Path $Out "pg"
function Stop-Rig {
    Copy-Item (Join-Path $copy "nhllegacy_p1.log"), (Join-Path $repo "out\online-test\blaze\blaze.log") $Out -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    if (Test-Path $pg) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m immediate *> $null }
}
if ($Drop) { Stop-Rig; exit 0 }
$other = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -notlike "$repo\*" })
if ($other) { throw "a game is open ($($other[0].Path)): close it first" }
$summary = Join-Path $Out "summary.txt"
Set-Content $summary "hut_gear_tabs.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe"
$failed = 0
function Say([string]$s) { Write-Host $s; Add-Content $summary $s }
function Check([string]$what, $pass) { if (-not $pass) { $script:failed++ }; Say ("{0} {1}" -f $(if ($pass) { "PASS" } else { "FAIL" }), $what) }
function Step([string]$name, [string]$keys) {
    $png = Join-Path $copy "$name.png"
    Remove-Item $png -ErrorAction SilentlyContinue
    Set-Content -Encoding ascii (Join-Path $copy "pad.tmp") (@($keys -split ";" | ForEach-Object { $_.Trim() }) + "shot $name")
    Move-Item -Force (Join-Path $copy "pad.tmp") (Join-Path $copy "pad.txt")
    for ($i = 0; $i -lt 200 -and -not (Test-Path $png); $i++) { Start-Sleep -Milliseconds 500 }
    if (-not (Test-Path $png)) { throw "no screenshot at $name" }
    Start-Sleep -Milliseconds 300
    Copy-Item $png (Join-Path $Out "$name.png")
}
function Sql([string]$sql) {
    $o = $sql | & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -v ON_ERROR_STOP=1 -tA -q
    if ($LASTEXITCODE) { throw "psql failed" }
    @($o)
}
function Active([int]$state) { "$(Sql "SELECT card_id FROM hut_cards WHERE state_id = $state")" }  # 100 logo, 101 home, 102 away, 104 arena
function Gear { $g = @{}; foreach ($s in 100, 101, 102, 104) { $g[$s] = Active $s }; $g }
function Changed($was) { $now = Gear; (@($now.Keys | Where-Object { $now[$_] -ne $was[$_] } | Sort-Object) -join ",") }
# Cards to add: three home and away jerseys, logos and arenas, and the best players and coach there are, all better than
# the starter pack's (which has no coach). A club that is not ours gets the same ones, better still. owners = 9 marks them.
$give = @'
CREATE TEMP TABLE want AS
  (SELECT carddbid db, teamid team, 11 kind, (isaway::int) away, 50 rating FROM fcc_kitcards WHERE NOT alternative AND teamid BETWEEN 2 AND 4)
  UNION ALL (SELECT carddbid, teamid, 13, 0, 50 FROM fcc_badges WHERE teamid BETWEEN 2 AND 4)
  UNION ALL (SELECT carddbid, 0, 12, 0, 50 FROM fcc_stadium ORDER BY carddbid DESC LIMIT 3)
  UNION ALL SELECT carddbid, teamid, fieldpos, 0, rating FROM (SELECT *,
      row_number() OVER (PARTITION BY fieldpos ORDER BY rating DESC, carddbid) n FROM fcc_playercards WHERE legacy = 0 AND carddbid < 1 << 24) p
    WHERE n <= CASE WHEN fieldpos = 5 THEN 2 WHEN fieldpos IN (3, 4) THEN 3 ELSE 4 END
  UNION ALL (SELECT carddbid, 0, 7, 0, 75 FROM fcc_headcoachcards
    ORDER BY (SELECT sum(((amount >> (3 * i)) & 7) - 2) FROM generate_series(0, 9) i WHERE (attribute >> i) & 1 = 1) DESC NULLS LAST LIMIT 1);
INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, injury_type, morale, owners,
    preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, date_issued, team_id, list_training_cards,
    uses_remaining, deck_type)
  SELECT u.user_id, CASE WHEN f.carddbid IS NULL THEN '{}' ELSE ARRAY[f.attribute1, f.attribute2, f.attribute3, f.attribute4, f.attribute5, 0, 0, 0] END, 1, w.db, w.away, 0, 99, 0, 0,
    0, 9, COALESCE(f.preferredposition, 0), 0, 0, w.rating + u.better, 0, '{}', w.kind, 0, w.team, '{}', 99, 7
  FROM want w CROSS JOIN (SELECT user_id, 0 better FROM hut_squad_info UNION ALL SELECT user_id + 1, 10 FROM hut_squad_info) u LEFT JOIN fcc_playercards f ON w.kind <= 5 AND f.carddbid = w.db;
'@
try {
    if (Test-Path $pg) { throw "$pg exists: give an empty -Out" }
    & (Join-Path $PgBin "initdb.exe") -D $pg -U postgres -A trust -E UTF8 --no-sync *> (Join-Path $Out "initdb.log")
    Start-Process (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList "start -D `"$pg`" -l `"$Out\pg.log`" -o `"-p $PgPort -h 127.0.0.1 -F`""
    for ($i = 0; $i -lt 60; $i++) { & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null; if ($LASTEXITCODE -eq 0) { break }; Start-Sleep -Milliseconds 500 }
    & (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres rinkside
    # A new profile: the presses below answer its first-launch questions.
    Remove-Item (Join-Path $copy "user") -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $copy "nhllegacy_p1.log") -ErrorAction SilentlyContinue
    $env:RINKSIDE_SERVERS = "rust"; $env:NHL_TEST_LIGHT = "1"; $env:NHL_MUTE = "1"; $env:NHL_FULLSCREEN_MENU = "0"
    $env:RINKSIDE_RIG_ARGS = "--window_width 640 --window_height 360 --audio_mute"
    & (Join-Path $PSScriptRoot "online_test.ps1") -Keep -Exe $Exe -GameRoot $GameRoot -Count 1 `
        -Database "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside" *> (Join-Path $Out "start.log")
    Start-Sleep 25
    # PRESS START, the first launch's questions (level, gameplay, controls, favorite team, no tutorial), the main menu, HOCKEY ULTIMATE TEAM (six down), name the club, Yes, the starter pack, New Items' arena, the hub.
    Step "00_start" "START;wait 24000"
    Step "01_main" (((1..5 | ForEach-Object { "A;wait 6500" }) -join ";") + ";wait 4000")
    Step "02_hut" ((1..6 | ForEach-Object { "DOWN;wait 1000" }) + "A;wait 14000" -join ";")
    Step "03_club" "A;wait 6000;A;wait 3000;UP;wait 500;A;wait 14000"
    if ("$(Sql 'SELECT count(*) FROM hut_squad_info')" -ne "1") { throw "the club was not made (03_club.png)" }
    Step "04_hub" "A;wait 7000;Y;wait 4000;A;wait 6000"
    Sql $give | Out-Null
    $best = Sql "SELECT string_agg(c.card_id::text, ',') FROM hut_cards c JOIN hut_squad_info s USING (user_id) WHERE c.owners = 9 AND c.sub_type <= 7"
    if ($Hold) { Say "holding: $copy\pad.txt"; exit 0 }

    # My Collection: its last tabs are Logos and Jerseys. Item Options, Make This Item Active.
    $equip = "A;wait 2000;DOWN;wait 400;DOWN;wait 400;A;wait 5000"
    Step "05_collection" "DOWN;wait 600;DOWN;wait 600;A;wait 9000;Y;wait 5000;A;wait 6000;$((1..26 | ForEach-Object { "RIGHT;wait 400" }) -join ";");wait 800"
    $was = Gear
    Step "06_jerseys" "A;wait 5000;$equip"
    Check "My Collection > Jerseys equips a jersey" ((Changed $was) -match "^(101|102)$")
    $was = Gear
    Step "07_logos" "B;wait 4000;LEFT;wait 1200;A;wait 5000;$equip"
    Check "My Collection > Logos equips a logo" ((Changed $was) -eq "100")

    # My Team, past its two tutorials; LT goes from Line 1 to the last page. Item Options, Swap with My Collection, the first.
    Step "08_my_team" "B;wait 3500;B;wait 3500;B;wait 6000;UP;wait 500;A;wait 8000;Y;wait 5000;Y;wait 3000"
    foreach ($page in @(@("Arena", 104), @("Logos", 100), @("Away Jersey", 102), @("Home Jersey", 101))) {
        $was = Gear
        Step "09_$($page[0] -replace ' ', '_')" "LT;wait 2500;A;wait 2000;A;wait 3500;A;wait 5500"
        Check "My Team > $($page[0]) changes it and nothing else" ((Changed $was) -eq "$($page[1])")
    }

    $was = Gear
    Step "10_equip_best" "LB;wait 2500;UP;wait 500;A;wait 12000"
    Step "11_saved" "B;wait 6000"
    $squad = "hut_squad_info s, unnest(s.players[1:20] || s.manager) p JOIN hut_cards c ON c.card_id = p WHERE s.active"
    Check "Equip Best Team dresses the 20 best players and the best coach" ("$(Sql "SELECT count(*) FROM $squad AND p IN ($best)")" -eq "21")
    Check "Equip Best Team only takes the club's own cards" ("$(Sql "SELECT count(*) FROM hut_squad_info s, unnest(s.players || s.manager) p JOIN hut_cards c ON c.card_id = p WHERE c.user_id <> s.user_id")" -eq "0")
    Check "Equip Best Team leaves the jerseys, logo and arena" ((Changed $was) -eq "")
    Check "the game saved the lines it built (star rating $(Sql "SELECT star_rating FROM hut_squad_info WHERE active"))" ([int]"$(Sql "SELECT star_rating FROM hut_squad_info WHERE active")" -ge 90)
    Check "the game runs on, without a fatal error" ((Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$repo\*" }) -and
        -not (Select-String (Join-Path $copy "nhllegacy_p1.log") -Pattern "[FATAL]" -SimpleMatch))
    Check "the server did not fail on a request" (-not (Select-String (Join-Path $repo "out\online-test\blaze\blaze.err.log") -Pattern "panicked"))
} catch { $failed++; Say "FAIL $($_.Exception.Message)" } finally { if ($failed -or -not $Hold) { Stop-Rig } }
Say $(if ($failed) { "FAILED: $failed" } else { "ALL PASS" })
exit [int]($failed -gt 0)
