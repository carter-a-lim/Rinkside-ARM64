# HUT: a lineup changed outside the game reaches the running game, and the game's own changes stand
# (online/client/hut/hut_squad_reload.cpp, documentation/servers/zamboni-hut.md "The website's HUT tab"). What could fail, each a check:
#   - the game saves its old lineup over the website's                -> the squad in the database after the game's refused save
#   - the refused game never learns the new lineup                    -> its log, and its next save, which must be taken
#   - the F1 menu's HUT page doesn't show or doesn't change the lineup -> the squad after Equip Best Team pressed in it
#   - the game misses a change made in the F1 menu                    -> its log, and its next save
#   - My Team, open in the game, keeps showing the old one          -> picture 09, after two changes (looked at by hand)
#   - the game's Equip Best Team fails while a line has an empty slot  -> 07, after the website took a player out
#   - a page of the F1 menu fails or crashes the game                 -> a picture of each, the log and the process
# A throwaway PostgreSQL cluster, the local Rust servers and one light copy, whose new club is given better players.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\hut_lineup_sync.ps1 -Out <empty dir> -GameRoot <game> -PgBin <dir>
# <Out>\summary.txt: PASS/FAIL per check; a picture of every step and the logs beside. About 5 minutes.
# -Hold: stops with the copy on My Team and everything running, to look around by hand (pad.txt); -Drop ends it.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55448,
    [switch]$Hold,
    [switch]$Drop
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$copy = Join-Path $repo "out\online-local\p1"
$log = Join-Path $copy "nhllegacy_p1.log"
$api = "http://127.0.0.1:8470"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$pg = Join-Path $Out "pg"
function Stop-Rig {
    Copy-Item $log, (Join-Path $repo "out\online-test\blaze\blaze.log"), (Join-Path $repo "out\online-test\matchserver.log") $Out -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    if (Test-Path $pg) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m immediate *> $null }
}
if ($Drop) { Stop-Rig; exit 0 }
$other = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -notlike "$repo\*" })
if ($other) { throw "a game is open ($($other[0].Path)): close it first" }
$summary = Join-Path $Out "summary.txt"
Set-Content $summary "hut_lineup_sync.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe"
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
function Logged([string]$text) { @(Select-String -Path $log -Pattern $text -SimpleMatch).Count }
function Squad { "$(Sql 'SELECT players FROM hut_squad_info WHERE active')" }
# The website's own requests, signed in as the player.
function Site([string]$what, $body) {
    Invoke-RestMethod "$api/api/hut/$what" -Method Post -Headers @{ Authorization = "Bearer $script:token" } -ContentType "application/json" -Body ($body | ConvertTo-Json)
}
# The Guide button until the overlay says the F1 menu is `state` ("open" / "shut").
function MenuTo([string]$state) {
    for ($i = 0; $i -lt 5; $i++) {
        $last = @(Select-String -Path $log -Pattern "\[overlay\] menu (open|shut)" | ForEach-Object { $_.Matches[0].Groups[1].Value }) | Select-Object -Last 1
        if ($last -eq $state -or (-not $last -and $state -eq "shut")) { return }
        Add-Content (Join-Path $copy "pad.txt") "GUIDE 200`nwait 300"
        Start-Sleep -Milliseconds 2500
    }
    throw "the F1 menu isn't $state"
}
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class HlWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int t, uint flags);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint message, IntPtr w, IntPtr l);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
"@
[HlWin]::SetProcessDPIAware() | Out-Null
function Window { (Get-Process nhllegacy | Where-Object { $_.Path -like "$repo\*" } | Select-Object -First 1).MainWindowHandle }
# The window 1280x720 inside, whatever the PC's scaling made of it: the points pressed below are of that size.
function Resize {
    $h = Window
    1..3 | ForEach-Object {
        $r = New-Object HlWin+RECT; [HlWin]::GetClientRect($h, [ref]$r) | Out-Null
        if ($r.R -eq 1280 -and $r.B -eq 720) { return }
        $script:w = $(if ($script:w) { $script:w + 1280 - $r.R } else { 1296 }); $script:t = $(if ($script:t) { $script:t + 720 - $r.B } else { 759 })
        [HlWin]::SetWindowPos($h, [IntPtr]::Zero, 0, 0, $script:w, $script:t, 0x16) | Out-Null; Start-Sleep 1
    }
}
# The copy's window with the F1 menu (Step's pictures are the game's image alone).
function Picture([string]$name) {
    $h = Window; $r = New-Object HlWin+RECT
    [HlWin]::GetClientRect($h, [ref]$r) | Out-Null
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [HlWin]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save((Join-Path $Out "$name.png")); $bmp.Dispose()
}
# The mouse, told to this window only (the PC's pointer stays where it is). Points in the window's own pixels.
function Mouse([uint32]$message, [int]$x, [int]$y, [int]$down = 0) {
    [HlWin]::PostMessage((Window), $message, [IntPtr]$down, [IntPtr](($y -shl 16) -bor $x)) | Out-Null
    Start-Sleep -Milliseconds 120
}
function Wheel([int]$notches) {  # over the middle of the menu; down is negative
    Mouse 0x200 640 450
    $p = New-Object HlWin+POINT; $p.X = 640; $p.Y = 450; [HlWin]::ClientToScreen((Window), [ref]$p) | Out-Null
    1..[Math]::Abs($notches) | ForEach-Object {
        [HlWin]::PostMessage((Window), 0x20A, [IntPtr]([long]([Math]::Sign($notches) * 120) -shl 16), [IntPtr](($p.Y -shl 16) -bor ($p.X -band 0xffff))) | Out-Null
        Start-Sleep -Milliseconds 150
    }
    Start-Sleep -Milliseconds 500
}
function Click([int]$x, [int]$y) { Mouse 0x200 $x $y; Mouse 0x201 $x $y 1; Mouse 0x202 $x $y; Start-Sleep -Milliseconds 600 }
function Drag([int]$x, [int]$y, [int]$toX, [int]$toY) {
    Mouse 0x200 $x $y; Mouse 0x201 $x $y 1
    1..6 | ForEach-Object { Mouse 0x200 ([int]($x + ($toX - $x) * $_ / 6)) ([int]($y + ($toY - $y) * $_ / 6)) 1 }
    Mouse 0x202 $toX $toY; Start-Sleep -Milliseconds 600
}
# Players better than the starter pack's, for a new club. owners = 9 marks them.
$give = @'
INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, injury_type, morale, owners,
    preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, date_issued, team_id, list_training_cards,
    uses_remaining, deck_type)
  SELECT s.user_id, ARRAY[f.attribute1, f.attribute2, f.attribute3, f.attribute4, f.attribute5, 0, 0, 0], 1, f.carddbid, 0, 0, 99, 0, 0,
    0, 9, f.preferredposition, 0, 0, f.rating, round((f.attribute1 + f.attribute2 + f.attribute3 + f.attribute4 + f.attribute5)::float8 ^ 3 / 500000)::int - 5, '{}', f.fieldpos, 0, f.teamid, '{}', 99, 7
  FROM hut_squad_info s CROSS JOIN (SELECT *, row_number() OVER (PARTITION BY fieldpos ORDER BY rating DESC, carddbid) n
    FROM fcc_playercards WHERE legacy = 0 AND carddbid < 1 << 24) f
  WHERE f.n <= CASE WHEN fieldpos = 5 THEN 2 WHEN fieldpos IN (3, 4) THEN 3 ELSE 4 END;
'@
try {
    if (Test-Path $pg) { throw "$pg exists: give an empty -Out" }
    & (Join-Path $PgBin "initdb.exe") -D $pg -U postgres -A trust -E UTF8 --no-sync *> (Join-Path $Out "initdb.log")
    Start-Process (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList "start -D `"$pg`" -l `"$Out\pg.log`" -o `"-p $PgPort -h 127.0.0.1 -F`""
    for ($i = 0; $i -lt 60; $i++) { & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null; if ($LASTEXITCODE -eq 0) { break }; Start-Sleep -Milliseconds 500 }
    & (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres rinkside
    # A new profile: the presses below answer its first-launch questions.
    Remove-Item (Join-Path $copy "user") -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $log -ErrorAction SilentlyContinue
    $env:RINKSIDE_SERVERS = "rust"; $env:NHL_TEST_LIGHT = "1"; $env:NHL_MUTE = "1"; $env:NHL_FULLSCREEN_MENU = "0"
    $env:RINKSIDE_RIG_ARGS = "--window_width 1280 --window_height 720 --audio_mute"
    & (Join-Path $PSScriptRoot "online_test.ps1") -Keep -Exe $Exe -GameRoot $GameRoot -Count 1 -BlazeApi `
        -Database "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside" *> (Join-Path $Out "start.log")
    $script:token = (Invoke-RestMethod "$api/api/login" -Method Post -ContentType "application/json" -Body (@{ username = "Player1"; password = "online-test" } | ConvertTo-Json)).token
    Start-Sleep 25
    # As hut_gear_tabs.ps1: the first launch's questions, HOCKEY ULTIMATE TEAM, a new club, the hub.
    Step "00_start" "START;wait 24000"
    Step "01_main" (((1..5 | ForEach-Object { "A;wait 8000" }) -join ";") + ";wait 4000")
    Step "02_hut" ((1..6 | ForEach-Object { "DOWN;wait 1000" }) + "A;wait 14000" -join ";")
    Step "03_club" "A;wait 6000;A;wait 3000;UP;wait 500;A;wait 14000"
    if ("$(Sql 'SELECT count(*) FROM hut_squad_info')" -ne "1") { throw "the club was not made (03_club.png)" }
    Step "04_hub" "A;wait 7000;Y;wait 4000;A;wait 6000"
    Sql $give | Out-Null
    # My Team, past its two tutorials.
    Step "05_my_team" "DOWN;wait 600;A;wait 9000;Y;wait 5000;Y;wait 4000"
    Resize
    if ($Hold) { Say "holding: $copy\pad.txt"; exit 0 }

    # 1. The website puts the best centre on line 1 while the game shows My Team.
    $l = Site "lineup" @{}
    $centre = "$(Sql 'SELECT card_id FROM hut_cards WHERE owners = 9 AND sub_type = 0 ORDER BY rating DESC, card_id LIMIT 1')"
    $r = Site "dress" @{ op = "put"; slot = 1; card = [int]$centre; v = $l.v }
    $site = Squad
    Check "the website puts a player on line 1" ($r.places[$r.lines[1]] -eq [int]$centre -and $site -match "\b$centre\b")
    # The game, which doesn't know, saves its own lineup: the left wing and the first reserve change places.
    $refused = Logged "[hut] the lineup wasn't saved"; $asked = Logged "[hut] the lineup changed outside the game: asked for it again"
    Step "06_game_saves_old" "X;wait 2000;RIGHT;wait 1200;A;wait 9000"
    Check "the game's old lineup is refused" ((Logged "[hut] the lineup wasn't saved") -gt $refused)
    Check "the website's lineup is untouched" ((Squad) -eq $site)
    Check "the game asks for the new lineup" ((Logged "[hut] the lineup changed outside the game: asked for it again") -gt $asked)
    # Now it knows: its next save counts, also with a hole in the lines.
    Site "dress" @{ op = "remove"; card = [int]$centre; v = (Site "lineup" @{}).v } | Out-Null
    Step "07a_with_a_hole" "B;wait 5000;A;wait 6000"
    $best = Sql "SELECT string_agg(card_id::text, ',') FROM hut_cards WHERE owners = 9"
    $refused = Logged "[hut] the lineup wasn't saved"
    Step "07b_game_saves_new" "LB;wait 2500;UP;wait 500;A;wait 12000"
    $full = Sql "SELECT count(*) FROM hut_squad_info s, unnest(s.players[1:20]) p WHERE s.active AND p IN ($best)"
    $holes = Sql "SELECT count(*) FROM hut_squad_info s, unnest(s.lines[1:52]) l WHERE s.active AND l < 0"
    Check "the game's Equip Best Team is saved: 20 of the best, no empty slot (20, 0): $full, $holes" ((Logged "[hut] the lineup wasn't saved") -eq $refused -and "$full $holes" -eq "20 0")

    # 2. The F1 menu, over My Team: two defensemen change places, Equip Best Team, and its other views.
    Site "dress" @{ op = "remove"; card = [int]$centre; v = (Site "lineup" @{}).v } | Out-Null
    MenuTo "open"
    for ($i = 0; $i -lt 10; $i++) {
        $page = @(Select-String -Path $log -Pattern "\[overlay\] page (\d+)" | ForEach-Object { $_.Matches[0].Groups[1].Value }) | Select-Object -Last 1
        if ($page -eq "8") { break }
        Add-Content (Join-Path $copy "pad.txt") "RB`nwait 300"; Start-Sleep -Milliseconds 1500
    }
    Check "the F1 menu has a HUT page" ($page -eq "8")
    Start-Sleep 8
    Picture "08_f1_my_team"
    Wheel -3
    $asked = Logged "[hut] the lineup changed outside the game: asked for it again"
    $was = Site "lineup" @{}
    Drag 550 302 718 302; Start-Sleep 3
    $now = Site "lineup" @{}
    Picture "08_f1_dragged"
    Check "a drag in the F1 menu swaps the defensemen" ($was.lines[12] -ne $was.lines[13] -and $now.places[$now.lines[12]] -eq $was.places[$was.lines[13]] -and $now.places[$now.lines[13]] -eq $was.places[$was.lines[12]])
    Click 165 514; Click 165 514; Start-Sleep 3
    Picture "08_f1_best"
    $now = Site "lineup" @{}
    Check "Equip Best Team in the F1 menu fills the lineup" (@($now.places[0..19] | Where-Object { $_ -eq 0 }).Count -eq 0 -and @($now.lines | Where-Object { $_ -lt 0 }).Count -eq 0)
    Check "the game asks for the lineup after each change" ((Logged "[hut] the lineup changed outside the game: asked for it again") -ge $asked + 2)
    Wheel 12
    Click 201 182; Start-Sleep 3; Picture "08_f1_teams"
    Click 280 182; Start-Sleep 3; Picture "08_f1_auctions"
    Click 361 182; Start-Sleep 3; Picture "08_f1_packs"
    MenuTo "shut"
    # A menu whose drawing failed no longer shuts: the check of its pages.
    Check "the F1 menu shuts after its four pages" $true
    Step "09_my_team_after_f1" "wait 1500"
    # What the game holds now is what it saves: a swap of its own on top.
    $refused = Logged "[hut] the lineup wasn't saved"
    Step "10_game_again" "X;wait 2000;RIGHT;wait 1200;A;wait 9000"
    $last = Site "lineup" @{}
    Check "a swap in the game after the F1 menu's change is saved on top of it" ((Logged "[hut] the lineup wasn't saved") -eq $refused -and
        $now.places[20..29] -contains $last.places[$last.lines[0]] -and $last.places[20..29] -contains $now.places[$now.lines[0]] -and
        $last.places[$last.lines[1]] -eq $now.places[$now.lines[1]] -and $last.places[$last.lines[2]] -eq $now.places[$now.lines[2]])
    Check "the game is running, no fatal error, no server panic" (@(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$repo\*" }).Count -eq 1 -and
        (Logged "[FATAL]") -eq 0 -and @(Select-String -Path (Join-Path $repo "out\online-test\blaze\blaze.log"), (Join-Path $repo "out\online-test\matchserver.log") -Pattern "panicked").Count -eq 0)
} catch { $failed++; Say "FAIL $($_.Exception.Message)" } finally { if ($failed -or -not $Hold) { Stop-Rig } }
Say $(if ($failed) { "FAILED: $failed" } else { "ALL PASS" })
exit [int]($failed -gt 0)
