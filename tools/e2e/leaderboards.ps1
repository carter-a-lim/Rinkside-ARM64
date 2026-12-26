# The weekly, monthly and all-time leaderboards in the game, and the leaders' glowing names. End to end on this PC:
#   1. a light game folder of its own (out\leaderboards-game: links for what the game only reads, _mods copied), a
#      throwaway PostgreSQL cluster, the local Rust servers and one copy signed in as Player1
#   2. EASHL games put in the database on both sides of the week's and the month's start, and ranked games settled:
#      each period has another leader
#   3. the main menu's Leaderboards (Ranked Versus) and EASHL's Player Stats, walked through their period dropdowns:
#      Blaze must be asked for each period's board, and every step has a screenshot
#   4. Player1's name (a leader) must be drawn in a leader's colour by the menus ([lobby-pictures] leader)
#   -Hold <s>   stop at the main menu for that long (pad: out\online-local\p1\pad.txt; a file named stop in <Out>
#               ends it), to try a route by hand
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\leaderboards.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>
# Needs a client build and `cargo build --release -p rinkside-blaze -p rinkside-match -p rinkside-relay`.
# <Out>\summary.txt ends with PASS/FAIL per check; result.json holds the same; logs and screenshots beside. Exit 1 on a failure.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55436,
    [int]$Hold = 0,
    [string]$Lock = "default",
    [int]$Budget = 300
)
$ErrorActionPreference = "Stop"
if ($Lock -eq "default") { $Lock = & "$PSScriptRoot\rig\default_lock.ps1" }   # not in param(): empty $PSScriptRoot there under -File
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$copy = Join-Path $repo "out\online-local\p1"
$log = Join-Path $copy "nhllegacy_p1.log"
$blazeLog = Join-Path $repo "out\online-test\blaze\blaze.log"
$api = "http://127.0.0.1:8470"
$GameRoot = (Resolve-Path $GameRoot).Path
if (-not (Test-Path (Join-Path $repo $Exe))) { throw "no build at $Exe" }
$other = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -notlike "$repo\*" })
if ($other) { throw "a game is open ($($other[0].Path)): close it first" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
. (Join-Path $PSScriptRoot "logscan.ps1")
$summary = Join-Path $Out "summary.txt"
$clock = [Diagnostics.Stopwatch]::StartNew()
$verdicts = New-Object System.Collections.Generic.List[object]
function Say([string]$s) {
    $line = "[leaderboards {0,4}s] {1}" -f [int]$clock.Elapsed.TotalSeconds, $s
    Write-Host $line; Add-Content -Path $summary -Value $line
}
function Verdict([string]$what, $pass, [string]$detail = "") {
    $verdicts.Add([pscustomobject]@{ check = $what; pass = [bool]$pass; detail = $detail })
}
function Send([string[]]$lines) {
    $bytes = [Text.Encoding]::ASCII.GetBytes(($lines -join "`r`n") + "`r`n")
    for ($try = 1; ; $try++) {
        try {
            $fs = [IO.File]::Open((Join-Path $copy "pad.txt"), "Append", "Write", "ReadWrite, Delete")
            try { $fs.Write($bytes, 0, $bytes.Length) } finally { $fs.Dispose() }
            return
        } catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 100 }
    }
}
$script:game = 0
function Pause([double]$s) {
    if ($clock.Elapsed.TotalSeconds -ge $Budget) { throw "over the $Budget s budget" }
    if ($game -and -not (Get-Process -Id $game -ErrorAction SilentlyContinue)) { throw "the game is gone (a crash: see its log)" }
    Start-Sleep -Milliseconds ([int]($s * 1000))
}
function Draws { $m = LogMatch $log "draws/frame=(\d+)" -Last; if ($m) { [int]$m.Groups[1].Value } else { 0 } }
function Until([string]$what, [int]$max, [scriptblock]$cond) {
    $end = $clock.Elapsed.TotalSeconds + $max
    while (-not (& $cond)) {
        if ($clock.Elapsed.TotalSeconds -ge $end) { WindowShot "99_stuck"; throw "no $what after $max s" }
        Pause 0.25
    }
    Say $what
}
function Count([string]$file, [string]$pattern) { @(Select-String -Path $file -Pattern $pattern -ErrorAction SilentlyContinue).Count }
# Presses, then waits for one more line like $until in $file.
function Go([string]$what, [string[]]$press, [string]$file, [string]$until, [int]$max = 20) {
    $before = Count $file $until
    Send $press
    Until $what $max { (Count $file $until) -gt $before }
}
Add-Type -AssemblyName System.Drawing
if (-not ("LbWin" -as [type])) {
    Add-Type @"
using System; using System.Runtime.InteropServices;
public static class LbWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
}
[LbWin]::SetProcessDPIAware() | Out-Null
# The window with the overlay on it (the pad's "shot" has only the game's own picture).
function WindowShot([string]$name) {
    $h = (Get-Process -Id $game -ErrorAction SilentlyContinue).MainWindowHandle
    $r = New-Object LbWin+RECT
    if (-not $h -or -not [LbWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [LbWin]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save((Join-Path $Out "$name.png")); $bmp.Dispose()
}

$rig = Join-Path $repo "out\leaderboards-game"
function MakeGame {
    New-Item -ItemType Directory -Force $rig | Out-Null
    foreach ($e in Get-ChildItem -Force $GameRoot) {
        $to = Join-Path $rig $e.Name
        if ($e.Name -eq "_mods" -or (Test-Path -LiteralPath $to)) { continue }
        if ($e.PSIsContainer) { New-Item -ItemType Junction -Path $rig -Name $e.Name -Target $e.FullName | Out-Null }
        else { New-Item -ItemType HardLink -Path $rig -Name $e.Name -Target $e.FullName | Out-Null }
    }
    $mods = Join-Path $rig "_mods"
    if ((Test-Path $mods) -and ((Get-Item -Force $mods).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "$mods is a link: remove it" }
    New-Item -ItemType Directory -Force $mods | Out-Null
    foreach ($d in "fe", "db") {
        robocopy (Join-Path $GameRoot "_mods\$d") (Join-Path $mods $d) /MIR /NJH /NJS /NDL /NFL /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "copying _mods\$d failed ($LASTEXITCODE)" }
    }
    # The club menus as this checkout patches them (Around the League > Player Stats).
    $file = Join-Path $Out "patch_menus.py"
    @"
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import ui_patch
game = pathlib.Path(sys.argv[2])
for path, patch, _ in ui_patch.PATCHES:
    if path in (ui_patch.CUSTOM_LIBRARY, ui_patch.CLUB_CAMPUS_MENU):
        target = game / "_mods" / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(patch((game / "_compiled" / path).read_bytes())[0])
"@ | Set-Content -Encoding ascii $file
    py $file (Join-Path $repo "tools\content") $rig
    if ($LASTEXITCODE) { throw "patching the club menus failed" }
}
$pgData = Join-Path $Out "pg"
$connection = "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside"
function Sql([string]$sql) {
    $o = $sql | & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -v ON_ERROR_STOP=1 -qtA -f -
    if ($LASTEXITCODE) { throw "psql failed: $($sql.Substring(0, [Math]::Min(200, $sql.Length)))" }
    return ($o -join "`n").Trim()
}
function StartPg {
    Remove-Item -Recurse -Force $pgData -ErrorAction SilentlyContinue
    & (Join-Path $PgBin "initdb.exe") -D $pgData -U postgres -A trust -E UTF8 *> (Join-Path $Out "initdb.log")
    if ($LASTEXITCODE) { throw "initdb failed (initdb.log)" }
    # Not through a pipe and not waited for: the server is pg_ctl's child and would hold the rig.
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
}
# A player's Blaze id: the FNV-1a of its name in the online id space (friends_invites.cpp XuidForName).
function BlazeId([string]$name) {
    $h = [uint64]2166136261
    foreach ($b in [Text.Encoding]::ASCII.GetBytes($name.ToLower())) { $h = (($h -bxor $b) * 16777619) % 4294967296 }
    [long](0x0009000000000000 + $h)
}
# One EASHL game each: name, SQL time, position (4 centre, 0 goalie), goals, assists, saves of 40 shots.
function SeedEashl {
    $week = "date_trunc('week', timezone('utc', now()))"; $month = "date_trunc('month', timezone('utc', now()))"
    $games = @(
        @("Career_King", "timezone('utc', now()) - interval '200 days'", 4, 1500, 40, 0), @("Player1", "timezone('utc', now()) - interval '1 second'", 4, 60, 11, 0),
        @("Player1", "$month + interval '1 second'", 4, 100, 27, 0), @("Player1", "timezone('utc', now()) - interval '200 days'", 4, 1000, 39, 0),
        @("Week_Second", "$week + interval '1 second'", 4, 5, 9, 0), @("Week_Third", "$week + interval '1 second'", 4, 4, 1, 0), @("Month_Man", "$month + interval '1 second'", 4, 20, 2, 0),
        @("Before_Month", "$month - interval '1 minute'", 4, 25, 5, 0), @("Goalie_Now", "timezone('utc', now()) - interval '1 second'", 0, 0, 0, 38))
    $sql = "DO `$`$ DECLARE c TEXT; BEGIN FOREACH c IN ARRAY string_to_array('post,swin,gwin,got,gendphase,quit,disc,sgls,sass,splu,shit,gsht,gsav,gso,gmin,sovr,spos,stem,ssta,govr,gpos,gtem,gsta', ',') LOOP
        EXECUTE format('ALTER TABLE reports_otp ADD COLUMN IF NOT EXISTS %I BIGINT', c); END LOOP; END `$`$;`n"
    $id = 900
    foreach ($g in $games) {
        $id++
        $user = BlazeId $g[0]; $goalie = [int]($g[2] -eq 0)
        $sql += "INSERT INTO known_users (blaze_id, xuid, name, seen) VALUES ($user, $user, '$($g[0])', 0) ON CONFLICT DO NOTHING;
            INSERT INTO games (game_id, gtyp, created_at) VALUES ($id, 'gameType5', $($g[1])); INSERT INTO eashl_games (game_id, created) VALUES ($id, 0);
            INSERT INTO reports_otp (game_id, user_id, created_at, post, swin, gwin, gendphase, sgls, sass, gsht, gsav, gso, gmin, sovr, spos, stem, ssta)
                VALUES ($id, $user, $($g[1]), $($g[2]), $(1 - $goalie), $goalie, 0, $($g[3]), $($g[4]), $(40 * $goalie), $($g[5]), 0, 60, 80, 81, 82, 83);`n"
    }
    Sql $sql | Out-Null
    # Player1's points in each period, as the database's clock has it: each a number no other cell shows.
    $points = @{ all = 1237; month = 198; week = 71 }
    if ((Sql "SELECT $month + interval '1 second' >= $week") -eq "t") { $points.week = 198 }
    return $points
}
# Blaze makes its tables, then stops: it reads the report columns once, so the games go in before the rig's own start.
function MakeTables {
    $dir = Join-Path $Out "tables"
    New-Item -ItemType Directory -Force $dir | Out-Null
    "CoreServerIp: 127.0.0.1`nListenIp: 127.0.0.1`nHostRedirectorInstance: false`nDatabaseConnectionString: $connection`n" | Set-Content -Encoding ascii (Join-Path $dir "zamboni-config.yml")
    $blaze = Start-Process -FilePath (Join-Path $repo "online\rust\target\release\rinkside-blaze.exe") -WorkingDirectory $dir -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $dir "blaze.log") -RedirectStandardError (Join-Path $dir "blaze.err.log")
    try {
        Until "Blaze's tables" 60 { (Sql "SELECT count(*) FROM information_schema.tables WHERE table_name IN ('clubs','club_members','reports_otp','eashl_games','known_users')") -eq "5" }
        Pause 2
    } finally { Stop-Process -Id $blaze.Id -Force -ErrorAction SilentlyContinue; $blaze.WaitForExit(5000) | Out-Null }
}
# A text the menus laid out (NHL_HUD_TEXT_LOG; each logged once).
function Shown([string]$text) { [bool](LogMatch $log ("\[hud-text\] '?" + [regex]::Escape($text) + "'?( |$)")) }
# Presses, waits for a text of the screen they lead to, takes a screenshot.
function Step([string]$name, [string[]]$press, [string]$text, [string]$what) {
    Send $press
    $end = $clock.Elapsed.TotalSeconds + 12
    while ($clock.Elapsed.TotalSeconds -lt $end -and -not (Shown $text)) { Pause 0.25 }
    Pause 2
    WindowShot $name
    Verdict $what (Shown $text) "'$text'"
}

if ($Lock) {
    $lockEnd = (Get-Date).AddHours(2)
    while ($true) {
        try { New-Item -ItemType File $Lock -ErrorAction Stop | Out-Null; break }
        catch {
            if ((Get-Date) -gt $lockEnd) { throw "lock $Lock held for 2 h (delete it if no rig runs)" }
            Write-Host "[leaderboards] waiting for $Lock"; Start-Sleep -Seconds 15
        }
    }
}
Set-Content -Path $summary -Value ("leaderboards.ps1 at {0:yyyy-MM-dd HH:mm:ss}, exe {1}, game {2}" -f (Get-Date), $Exe, $GameRoot)
$clock.Restart()
$ok = $false
try {
    MakeGame
    StartPg
    MakeTables
    Sql ("WITH c AS (INSERT INTO clubs (name, settings, created) VALUES ('Rig Club', '{}', 1700000000) RETURNING club_id) " +
         "INSERT INTO club_members (user_id, name, club_id, status, since) SELECT $(BlazeId "Player1"), 'Player1', club_id, 2, 1700000000 FROM c") | Out-Null
    $points = SeedEashl
    Remove-Item (Join-Path $copy "nhllegacy_p1*.log") -ErrorAction SilentlyContinue
    $env:NHL_FPS_CAP = "60"; $env:NHL_APT_TRACE = "1"; $env:NHL_FAST_BOOT = "4"; $env:NHL_LOG_ASSET_OPENS = "1"
    $env:NHL_TEST_LIGHT = "1"; $env:NHL_LOBBY_PICTURES_LOG = "1"; $env:NHL_HUD_TEXT_LOG = "1"; $env:RINKSIDE_SERVERS = "rust"
    & (Join-Path $PSScriptRoot "online_test.ps1") -Count 1 -BlazeApi -Database $connection -Exe $Exe -GameRoot $rig | Out-Null
    $script:game = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$repo\*" })[0].Id
    Say "started"
    foreach ($n in "Rank_Rival", "Rank_Third") { Invoke-RestMethod "$api/api/register" -Method Post -ContentType "application/json" -Body (@{ username = $n; password = "online-test" } | ConvertTo-Json) | Out-Null }
    $i = 0
    foreach ($pair in @("Player1", "Rank_Rival"), @("Player1", "Rank_Third"), @("Rank_Third", "Rank_Rival")) {
        $i++
        Invoke-RestMethod "$api/api/server/results" -Method Post -ContentType "application/json" -Headers @{ "X-Server-Key" = "online-test-key" } `
            -Body (@{ match_id = "lb$i"; mode = "ranked_versus"; host = $pair[0]; guest = $pair[1]; host_score = 3; guest_score = 1 } | ConvertTo-Json) | Out-Null
    }
    # Kept 10 s by the match server.
    Until "the match server names Player1 a leader" 20 { $script:leaders = (Invoke-RestMethod "$api/api/online").leaders; $null -ne $leaders.Player1.glow }
    # A missing DLL only shows a message box: no log then.
    Until "the copy writes its log" 25 { Test-Path $log }
    $script:last = -9
    Until "past the title" 150 {
        if (-not (LogMatch $log "\[db-open\] db\\nhlng\.db")) { Send @("A 100"); return $false }
        $d = Draws
        if ($d -ge 55 -and $d -lt 85 -and $clock.Elapsed.TotalSeconds - $script:last -ge 3) { Send @("START"); $script:last = $clock.Elapsed.TotalSeconds }
        $d -ge 85
    }
    # A new profile's first-run questions, then the welcome screen.
    $script:last = -9
    Until "signed in and in the main menu" 120 {
        if (LogMatch $log "WelcomeBackScreen::_OnContinue") { return $true }
        if ($clock.Elapsed.TotalSeconds - $script:last -ge 2.5) { Send @("A 100"); $script:last = $clock.Elapsed.TotalSeconds }
        $false
    }
    Pause 2
    WindowShot "01_main"
    if ($Hold) {
        Say "holding for $Hold s"
        $stop = Join-Path $Out "stop"
        Remove-Item $stop -ErrorAction SilentlyContinue
        $end = $clock.Elapsed.TotalSeconds + $Hold
        $Budget = [int]$end + 60
        while ($clock.Elapsed.TotalSeconds -lt $end -and -not (Test-Path $stop)) {
            if (Test-Path "$stop-shot") { WindowShot (Get-Content "$stop-shot" -TotalCount 1); Remove-Item "$stop-shot" }
            Pause 0.5
        }
        throw "held"
    }
    # A chat line by a leader, for the screenshot (its name glows too).
    Send @("say good game")
    Pause 2
    WindowShot "01_chat"
    # The main menu's Leaderboards: Ranked Versus, its period dropdown on LB (open while held).
    $down = @("DOWN 100", "wait 600")
    Step "02_ranked_all" @("DOWN 100", "wait 900", "A 150") "Rank_Rival" "Ranked Versus, all-time"
    Step "03_ranked_periods" @("LB on") "This Week" "its dropdown lists the periods"
    Step "04_ranked_month" ($down + @("LB off")) "+31" "Ranked Versus, this month: by the rating gained"
    Step "05_ranked_week" (@("LB on", "wait 900") + $down + @("LB off")) "Gained" "Ranked Versus, this week"
    # EASHL > Around the League > Player Stats: position and period on LT, category on RT.
    Go "back in the main menu" @("B 150") $log "LoadBackground = game/background/NHLMainMenuBackground" 20
    Pause 5
    Go "the club campus" ($down + $down + $down + $down + @("A 150")) $log "ClubCampusMenu::OnShowMenuCallback" 40
    Send (@("wait 2500") + $down + $down + $down + $down + $down + @("A 150", "wait 2500"))
    Step "06_skaters_all" @("A 150") "$($points.all)" "Player Stats, skaters all-time"
    Step "07_skaters_periods" @("LT on") "Goalies This Week" "its dropdown lists positions and periods"
    Step "08_skaters_month" ($down + @("LT off")) "$($points.month)" "Player Stats, skaters this month"
    Step "09_skaters_week" (@("LT on", "wait 900") + $down + @("LT off")) "$($points.week)" "Player Stats, skaters this week"
    Step "10_goalies_week" (@("LT on", "wait 900") + $down + $down + $down + @("LT off")) "Goalie_Now" "Player Stats, goalies this week"
    $m = LogMatch $log "\[lobby-pictures\] leader: Player1 in ([0-9A-F]{6})"
    Verdict "the menus draw Player1's name in a leader's colour" ($m -and $m.Groups[1].Value -eq "FFC52E") $(if ($m) { $m.Groups[1].Value } else { "never" })
    $ok = $true
} catch {
    Say "stopped: $_"
} finally {
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop | Out-Null
    Start-Sleep -Seconds 1
    & (Join-Path $PgBin "pg_ctl.exe") stop -D $pgData -m fast *> $null
    if ($Lock) { Remove-Item $Lock -ErrorAction SilentlyContinue }
    Copy-Item $blazeLog, (Join-Path $repo "out\online-test\matchserver.log") $Out -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $copy "nhllegacy_p1*.log") $Out -ErrorAction SilentlyContinue
}
Verdict "run completed" $ok
$pass = -not @($verdicts | Where-Object { -not $_.pass })
Add-Content -Path $summary -Value (@("") + @($verdicts | ForEach-Object { "{0} {1}{2}" -f $(if ($_.pass) { "PASS" } else { "FAIL" }), $_.check, $(if ($_.detail) { ": $($_.detail)" } else { "" }) }) + "result: $(if ($pass) { 'PASS' } else { 'FAIL' })")
[pscustomobject]@{ pass = $pass; seconds = [int]$clock.Elapsed.TotalSeconds; checks = $verdicts } | ConvertTo-Json -Depth 4 | Set-Content -Encoding ascii (Join-Path $Out "result.json")
Get-Content $summary | Select-Object -Last ($verdicts.Count + 1) | Write-Host
if (-not $pass) { exit 1 }
