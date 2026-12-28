# EASHL club matches, 5 on 5 or 3 on 3 (tools/content/ui_patch.py CLUB_DRESSING_ROOM,
# online/client/lobby/club_format.cpp). End to end on this PC:
#   1. a light game folder of its own (out\club-game: links for what the game only reads, a real _mods
#      with the menus and this checkout's club patches), a throwaway PostgreSQL cluster, the local
#      servers and two copies, Player1 and Player2, each the owner of its own club
#   2. both go to EASHL > EASHL Seasons > Play Game (the dressing room), take centre, pick the format in
#      Room Captain's Options (-Format 3) or leave it (-Format 5), and search. With -Format 3 Player2 first
#      searches 5 vs 5 while Player1 waits in 3 vs 3: Blaze must not pair them
#   3. Blaze pairs the two clubs, both ready up, load the match and play it in step; 3 vs 3 club games
#      stay in the arena (no outdoor stadium)
#   -Format 5|3      the format both clubs search with (default 3)
#   -Lineup          the lineup check instead of a match: both are in one club, Player1 (captain) RW and
#                    Player2 LW. Player1's 3 vs 3 must reach Player2's copy, and his search must be stopped
#                    with a message; once Player2 plays LD it must start (Skaters 3)
#   -Practice 1|2    club practice instead of a match, by Player1 alone or with Player2 of the same club: the
#                    practice room, Start Practice, side select, and on the ice in step
#   -ToEnd           play the match to its end (forced goals, then the clock runs out) and check that
#                    both clubs' record and Online Season count it
#   -Hold <s>        stop at the main menu for that long (pads: out\online-local\p<N>\pad.txt; a file
#                    named stop in <Out> ends it), to try a route by hand
#   -Servers         rust (default) or csharp
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\club_3v3.ps1 -Out <dir> -GameRoot <game> -PgBin <dir>
# <Out>\summary.txt ends with PASS/FAIL per check; result.json holds the same; logs and screenshots beside.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [ValidateSet("5", "3")][string]$Format = "3",
    [ValidateSet("rust", "csharp")][string]$Servers = "rust",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55434,
    [int]$PlaySeconds = 45,
    [int]$Hold = 0,
    [switch]$Lineup,
    [ValidateSet(0, 1, 2)][int]$Practice = 0,
    [switch]$ToEnd,
    [string]$Lock = "default",
    [int]$Budget = 480
)
$ErrorActionPreference = "Stop"
if ($Lock -eq "default") { $Lock = & "$PSScriptRoot\rig\default_lock.ps1" }   # not in param(): empty $PSScriptRoot there under -File
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ol = Join-Path $repo "out\online-local"
$blazeLog = Join-Path $repo "out\online-test\blaze\blaze.log"
$GameRoot = (Resolve-Path $GameRoot).Path
if (-not (Test-Path (Join-Path $repo $Exe))) { throw "no build at $Exe" }
# A game someone is playing: fail before anything starts.
$other = @(Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -notlike "$repo\*" })
if ($other) { throw "a game is open ($($other[0].Path)): close it first" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
. (Join-Path $PSScriptRoot "logscan.ps1")
$summary = Join-Path $Out "summary.txt"
$clock = [Diagnostics.Stopwatch]::StartNew()
function Say([string]$s) {
    $line = "[club-3v3 {0,4}s] {1}" -f [int]$clock.Elapsed.TotalSeconds, $s
    Write-Host $line; Add-Content -Path $summary -Value $line
}
$verdicts = New-Object System.Collections.Generic.List[object]
function Verdict([string]$what, $pass, [string]$detail = "") {
    $verdicts.Add([pscustomobject]@{ check = $what; pass = [bool]$pass; detail = $detail })
}
function LogOf([int]$n) { Join-Path $ol "p$n\nhllegacy_p$n.log" }
# Copy n's whole log, its rotated parts (5 MB each, .2.log older than .1.log) first: offsets stay good.
function LogText([int]$n) {
    $files = @(Get-ChildItem (Join-Path $ol "p$n") -Filter "nhllegacy_p$n.*.log" -ErrorAction SilentlyContinue |
        Sort-Object { [int]($_.Name -replace '^.*\.(\d+)\.log$', '$1') } -Descending | ForEach-Object { $_.FullName }) + @(LogOf $n)
    $text = New-Object Text.StringBuilder
    foreach ($file in $files) {
        try {
            $fs = [IO.File]::Open($file, "Open", "Read", "ReadWrite, Delete")
            try { [void]$text.Append((New-Object IO.StreamReader $fs).ReadToEnd()) } finally { $fs.Dispose() }
        } catch { }
    }
    $text.ToString()
}
function LogSize([int]$n) { (LogText $n).Length }
function LogFrom([int]$n, [long]$from) { $t = LogText $n; if ($from -lt $t.Length) { $t.Substring($from) } else { "" } }
function Send([int]$n, [string[]]$lines) {
    $bytes = [Text.Encoding]::ASCII.GetBytes(($lines -join "`r`n") + "`r`n")
    for ($try = 1; ; $try++) {
        try {
            $fs = [IO.File]::Open((Join-Path $ol "p$n\pad.txt"), "Append", "Write", "ReadWrite, Delete")
            try { $fs.Write($bytes, 0, $bytes.Length) } finally { $fs.Dispose() }
            return
        } catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 100 }
    }
}
function Shots([string]$name) { foreach ($n in 1..2) { Send $n @("shot p_$name") } }
function Pause([double]$s) {
    if ($clock.Elapsed.TotalSeconds -ge $Budget) { throw "over the $Budget s budget" }
    foreach ($n in @($pids.Keys)) {
        if (-not (Get-Process -Id $pids[$n] -ErrorAction SilentlyContinue)) { throw "Player$n's game is gone" }
    }
    Start-Sleep -Milliseconds ([int]($s * 1000))
}
function Blaze([string]$pattern) { [bool](LogMatch $blazeLog $pattern) }
function Draws([int]$n) { $m = LogMatch (LogOf $n) "draws/frame=(\d+)" -Last; if ($m) { [int]$m.Groups[1].Value } else { 0 } }
function Until([string]$what, [int]$max, [scriptblock]$cond) {
    $end = $clock.Elapsed.TotalSeconds + $max
    while (-not (& $cond)) {
        if ($clock.Elapsed.TotalSeconds -ge $end) { Shots "99_stuck"; Pause 1.5; throw "no $what after $max s" }
        Pause 0.5
    }
    Say $what
}
# Sends $press to each copy and waits for $until in what its log says from then on.
function Go([string]$what, [int[]]$who, [string[]]$press, [string]$until, [int]$max = 30) {
    $from = @{}
    foreach ($n in $who) { $from[$n] = LogSize $n; Send $n $press }
    Until $what $max { @($who | Where-Object { (LogFrom $_ $from[$_]) -notmatch $until }).Count -eq 0 }
}

# Presses $button until the copy's log shows $handled (an early press can be dropped).
function Press([int]$n, [string]$button, [string]$handled) {
    for ($try = 1; ; $try++) {
        $from = LogSize $n
        Send $n @($button)
        $end = $clock.Elapsed.TotalSeconds + 0.8
        while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $from) -notmatch $handled) { Start-Sleep -Milliseconds 100 }
        if ((LogFrom $n $from) -match $handled) { break }
        if ($try -ge 10) { throw "Player$n never took $button" }
    }
}

# The game folder: _compiled and the archives are links into -GameRoot (the game only reads them), _mods is
# real: the shipped menus, texts and roster (copies), then the club menus as this checkout patches them. Added
# art and music are left out: the game falls back to its own.
$game = Join-Path $repo "out\club-game"
function MakeGame {
    New-Item -ItemType Directory -Force $game | Out-Null
    foreach ($e in Get-ChildItem -Force $GameRoot) {
        $to = Join-Path $game $e.Name
        if ($e.Name -eq "_mods" -or (Test-Path -LiteralPath $to)) { continue }
        if ($e.PSIsContainer) { New-Item -ItemType Junction -Path $game -Name $e.Name -Target $e.FullName | Out-Null }
        else { New-Item -ItemType HardLink -Path $game -Name $e.Name -Target $e.FullName | Out-Null }
    }
    $mods = Join-Path $game "_mods"
    if ((Test-Path $mods) -and ((Get-Item -Force $mods).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "$mods is a link: remove it" }
    New-Item -ItemType Directory -Force $mods | Out-Null
    foreach ($d in "fe", "db") {
        robocopy (Join-Path $GameRoot "_mods\$d") (Join-Path $mods $d) /MIR /NJH /NJS /NDL /NFL /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "copying _mods\$d failed ($LASTEXITCODE)" }
    }
    $code = @"
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import ui_patch
game = pathlib.Path(sys.argv[2])
for path, patch, _ in ui_patch.PATCHES:
    if path in (ui_patch.CUSTOM_LIBRARY, ui_patch.CLUB_DRESSING_ROOM, ui_patch.CLUB_CAMPUS_MENU, ui_patch.SIDE_SELECT):
        target = game / "_mods" / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(patch((game / "_compiled" / path).read_bytes())[0])
"@
    $file = Join-Path $Out "patch_menus.py"
    $code | Set-Content -Encoding ascii $file
    py $file (Join-Path $repo "tools\content") $game
    if ($LASTEXITCODE) { throw "patching the club menus failed" }
}

# PostgreSQL: a fresh cluster in <Out>\pg, trust auth, database rinkside (as otp_card.ps1's).
$pgData = Join-Path $Out "pg"
$connection = "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside"
function Sql([string]$sql) {
    $o = & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -v ON_ERROR_STOP=1 -tA -c $sql
    if ($LASTEXITCODE) { throw "psql failed: $sql" }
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
# From the main menu to the club's dressing room: EASHL is five down (Featured).
function ToDressingRoom([int[]]$who) {
    Pause 1.5  # a press while the menu still slides in is heard but moves nothing
    foreach ($n in $who) { for ($i = 1; $i -le 5; $i++) { Press $n "DOWN 100" "mainMenuItems::handleEvent"; Pause 0.4 } }
    Go "club campus" $who @("wait 500", "A 150") "clubcampusmenu\.big[\s\S]*ClubCampusMenu::OnShowMenuCallback" 40
    Go "EASHL Seasons" $who @("wait 1500", "A 150") "seasonalplayhub\.big[\s\S]*onAnimateInComplete"
    Go "the dressing room" $who @("wait 2500", "A 150") "clubdressroomscreen\.big[\s\S]*OnSettingChanged, key = CAP" 40
}
# From the main menu to the club's practice room: Practice is one below EASHL Seasons.
function ToPracticeRoom([int[]]$who) {
    Pause 1.5  # a press while the menu still slides in is heard but moves nothing
    foreach ($n in $who) { for ($i = 1; $i -le 5; $i++) { Press $n "DOWN 100" "mainMenuItems::handleEvent"; Pause 0.4 } }
    Go "club campus" $who @("wait 500", "A 150") "clubcampusmenu\.big[\s\S]*ClubCampusMenu::OnShowMenuCallback" 40
    Go "the practice room" $who @("wait 1500", "DOWN 150", "wait 700", "shot p_02_hub", "wait 1500", "A 150") "clubdressroomscreen\.big[\s\S]*OnSettingChanged, key = CAP" 40
}
# Player $n, highlighted on the bench, goes $ups rows up and takes that position (POS: C 1, RW 2, LW 3,
# RD 4, LD 5, G 6; the bench's first row is one below G).
function TakePosition([int]$n, [int]$pos) {
    $before = @(Select-String -Path $blazeLog -Pattern "Player$n sets POS=$pos" -ErrorAction SilentlyContinue).Count
    Send $n (@("wait 1000") + @("UP 150", "wait 500") * (7 - $pos) + @("A 150"))
    Until "Player$n at position $pos" 20 { @(Select-String -Path $blazeLog -Pattern "Player$n sets POS=$pos" -ErrorAction SilentlyContinue).Count -gt $before }
}
# Player $n, on the practice room's bench, takes a practice spot (POS 7 and up, 7 the top one): Player1 the
# top one, Player2 the one just above the bench.
function TakeSpot([int]$n) {
    Send $n (@("wait 1000") + @("UP 150", "wait 500") * $(if ($n -eq 1) { 6 } else { 1 }) + @("A 150"))
    Until "Player$n in a practice spot" 20 { Blaze "Player$n sets POS=([7-9]|1\d)" }
}
# The captain's Room Captain's Options: third row to 3 vs 3, Accept.
function PickThree([int]$n) {
    Go "Player$n picked 3 vs 3" $n @("wait 1500", "Y 150", "wait 1500", "shot p_03_options", "DOWN 150", "wait 500", "DOWN 150", "wait 500", "RIGHT 150",
        "wait 700", "shot p_04_three", "DOWN 150", "wait 500", "A 150") "\[club-format\] dressing room: 3 on 3[\s\S]*OnSettingChanged, key = FRM, value = 1"
}
function LastFormat([int]$n) { $m = [regex]::Matches((LogText $n), "\[club-format\] dressing room: (\S+ on \S+)"); if ($m.Count) { $m[$m.Count - 1].Groups[1].Value } else { "5 on 5" } }
function Searches([int]$n) { @(Select-String -Path $blazeLog -Pattern "Player$n`: searching \(mode 5" -ErrorAction SilentlyContinue).Count }
# A player's Blaze id: the FNV-1a of its name in the online id space (friends_invites.cpp XuidForName).
function BlazeId([string]$name) {
    $h = [uint64]2166136261
    foreach ($b in [Text.Encoding]::ASCII.GetBytes($name.ToLower())) { $h = (($h -bxor $b) * 16777619) % 4294967296 }
    [long](0x0009000000000000 + $h)
}

if ($Lock) {
    if (Split-Path $Lock) { New-Item -ItemType Directory -Force (Split-Path $Lock) | Out-Null }
    $lockEnd = (Get-Date).AddHours(2)
    while ($true) {
        try { New-Item -ItemType File $Lock -ErrorAction Stop | Out-Null; break }
        catch {
            if ((Get-Date) -gt $lockEnd) { throw "lock $Lock held for 2 h (delete it if no rig runs)" }
            Write-Host "[club-3v3] waiting for $Lock"; Start-Sleep -Seconds 15
        }
    }
}
Set-Content -Path $summary -Value ("club_3v3.ps1 -Format {0} at {1:yyyy-MM-dd HH:mm:ss}, exe {2}, game {3}, {4} servers" -f $Format, (Get-Date), $Exe, $GameRoot, $Servers)
$clock.Restart()
$ok = $false
$pids = @{}
try {
    MakeGame
    Say "game folder $game"
    StartPg
    foreach ($n in 1..2) { Remove-Item (Join-Path $ol "p$n\*.png"), (Join-Path $ol "p$n\nhllegacy_p$n*.log") -ErrorAction SilentlyContinue }
    $env:NHL_FPS_CAP = "60"
    # Three tries: a goalie can stop all of one try's shots, and 0-0 means a long overtime.
    if ($ToEnd) { $env:NHL_TEST_EVENTS = "600:goal:home;900:goal:home;1200:goal:home;1500:end" }
    $env:NHL_APT_TRACE = "1"
    $env:NHL_FAST_BOOT = "4"
    $env:NHL_LOG_ASSET_OPENS = "1"
    $env:NHL_TEST_LIGHT = "1"
    $env:RINKSIDE_TEST_READY_COUNTDOWN = "30"
    $env:RINKSIDE_SERVERS = if ($Servers -eq "rust") { "rust" } else { "" }
    & (Join-Path $PSScriptRoot "online_test.ps1") -Count 2 -Otp -BlazeApi -Database $connection -Exe $Exe -GameRoot $game | Out-Null
    foreach ($p in Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'") {
        foreach ($n in 1..2) { if ($p.CommandLine -like "*$ol\p$n\user*") { $pids[$n] = $p.ProcessId } }
    }
    Say "started"
    # A missing DLL only shows a message box: no log then.
    Until "both copies write their log" 25 { (Test-Path (LogOf 1)) -and (Test-Path (LogOf 2)) }
    # Each player owns a club before it signs in (its session takes the club from the sign-in).
    Until "Blaze's club tables" 60 { (Sql "SELECT count(*) FROM information_schema.tables WHERE table_name IN ('clubs','club_members')") -eq "2" }
    foreach ($n in 1..2) {
        Sql ("WITH c AS (INSERT INTO clubs (name, settings, created) VALUES ('Rig Club $n', '{}', 1700000000) RETURNING club_id) " +
             "INSERT INTO club_members (user_id, name, club_id, status, since) SELECT $(BlazeId "Player$n"), 'Player$n', club_id, 2, 1700000000 FROM c") | Out-Null
    }
    if ($Lineup -or $Practice) { Sql "UPDATE club_members SET club_id = (SELECT min(club_id) FROM clubs), status = 1 WHERE name = 'Player2'" | Out-Null }
    $last = @{ 1 = -9; 2 = -9 }
    Until "past the title" 150 {
        foreach ($n in 1..2) {
            if (-not (LogMatch (LogOf $n) "\[db-open\] db\\nhlng\.db")) { Send $n @("A 100"); continue }
            $d = Draws $n
            if ($d -ge 55 -and $d -lt 85 -and $clock.Elapsed.TotalSeconds - $last[$n] -ge 3) { Send $n @("START"); $last[$n] = $clock.Elapsed.TotalSeconds }
        }
        @(1..2 | Where-Object { (Draws $_) -lt 85 }).Count -eq 0
    }
    Until "signed in" 120 { (Blaze "Player1: logged in") -and (Blaze "Player2: logged in") }
    Until "in the main menu" 60 { @(1..2 | Where-Object { (LogText $_) -notmatch "WelcomeBackScreen::_OnContinue[\s\S]*Flow menu change: true" }).Count -eq 0 }
    Shots "01_main"
    if ($Hold) {
        Say "holding for $Hold s"
        $stop = Join-Path $Out "stop"
        Remove-Item $stop -ErrorAction SilentlyContinue
        $end = $clock.Elapsed.TotalSeconds + $Hold
        $Budget = [int]$end + 60
        while ($clock.Elapsed.TotalSeconds -lt $end -and -not (Test-Path $stop)) { Pause 1 }
        throw "held"
    }
    if ($Practice) {
        $who = 1..$Practice
        ToPracticeRoom $who
        foreach ($n in $who) { TakeSpot $n }
        Shots "05_room"
        Pause 2
        Send 1 @("X 150")
        Until "the practice game" 40 { Blaze $(if ($Practice -eq 1) { "match: Player1 practices alone" } else { "match: Player[12] (\(host\) vs|joins open game|practices alone)" }) }
        Until "side select" 40 { @($who | Where-Object { (LogText $_) -notmatch "nhlsideselectscreen\.big[\s\S]*onAnimateInComplete" }).Count -eq 0 }
        # Longer than CLUBS_CHECK_GROUP_DELAY_SECONDS (3 s), after which the game used to leave with one player.
        Pause 6
        Shots "08_sides"
        foreach ($n in $who) { Verdict "Player$n's side select keeps the session" ((LogText $n) -notmatch "does not meet the minimum number of users") }
        # A side each (away, home), then Set Ready.
        foreach ($n in $who) { Send $n @($(if ($n -eq 1) { "LEFT 150" } else { "RIGHT 150" }), "wait 800", "shot p_08_side", "wait 800") }
        Pause 2
        for ($try = 1; -not (Blaze "advanceGameState"); $try++) {
            if ($try -gt 8) { throw "never left side select" }
            foreach ($n in $who) { Send $n @("wait 1000", "A 150") }
            for ($i = 0; $i -lt 8 -and -not (Blaze "advanceGameState"); $i++) { Pause 0.5 }
        }
        Until "loaded" 90 { Blaze "All players are done loading" }
        Pause 5
        for ($i = 1; $i -le [Math]::Ceiling($PlaySeconds / 8); $i++) {
            foreach ($n in $who) { Send $n @("LX 24000 1500", "LY 24000 1500", "A", "LX -24000 1500", "LY -24000 1500", "X", "wait 1600", "shot p_10_play$i") }
            Pause 8
        }
        Verdict "practice with $Practice player(s) is on the ice after $PlaySeconds s" (-not (Blaze "game \d+: Player\d left|Player\d: disconnected"))
        foreach ($n in $who) {
            $behind = [regex]::Matches((LogText $n), "\[sync-check\] record .*out of step|\[sync-vote\].*out of step").Count
            Verdict "Player$n stayed in step" ($behind -eq 0) "$behind line(s)"
        }
    } elseif ($Lineup) {
        ToDressingRoom 1
        TakePosition 1 2
        ToDressingRoom 2
        TakePosition 2 3
        PickThree 1
        Until "Player2's copy has the room's format" 10 { (LastFormat 2) -eq "3 on 3" }
        Verdict "the captain's 3 vs 3 reaches the other member's copy" $true
        Shots "05_room"
        Pause 1.5
        $from = LogSize 1
        Send 1 @("X 150", "wait 2500", "shot p_06_refused")
        Pause 6
        $n0 = Searches 1
        Verdict "RW and LW: the 3 vs 3 search is stopped" ($n0 -eq 0) "$n0 search(es) reached Blaze"
        $dialog = [regex]::Match((LogFrom 1 $from), "_StartQuickMatch[\s\S]*?_ShowErrorDialog: text = (.*?), func")
        # The text itself needs a text database with TXT_CLUBS_3V3_LINEUP (roster_default.py); without it the dialog is empty.
        Verdict "RW and LW: a dialog stops it" $dialog.Success $(if ($dialog.Groups[1].Value.Trim()) { "text: $($dialog.Groups[1].Value)" } else { "its text is EMPTY: _mods has no text database with TXT_CLUBS_3V3_LINEUP" })
        Send 1 @("A 150")
        Send 2 @("wait 1000", "B 150")
        Until "Player2 back on the bench" 15 { Blaze "Player2 sets POS=(-1|0)" }
        TakePosition 2 5
        Pause 2
        Send 1 @("X 150")
        Until "Player1's search" 20 { (Searches 1) -ge 1 }
        Verdict "RW and LD: the 3 vs 3 search starts" $true
        Verdict "the search says Skaters 3" (Blaze "Player1: .*rules .*Skaters=3") ""
        Shots "07_searching"
        Pause 2
    } else {
        ToDressingRoom 1
        ToDressingRoom 2
        foreach ($n in 1..2) { TakePosition $n 1 }
        Pause 2
        if ($Format -eq "3") {
            PickThree 1
            Shots "05_room"
            Pause 1
            Send 1 @("X 150"); Send 2 @("X 150")
            Until "a 3 vs 3 and a 5 vs 5 search" 20 { (Searches 1) -ge 1 -and (Searches 2) -ge 1 }
            Pause 10
            $wrong = Blaze "match: Player"
            Verdict "a 3 vs 3 club and a 5 vs 5 club are not paired" (-not $wrong)
            if ($wrong) { throw "Blaze paired a 3 vs 3 club with a 5 vs 5 one" }
            Send 2 @("B 150")
            Until "Player2's search cancelled" 20 { (LogText 2) -match "key = STA, value = 1[\s\S]*key = STA, value = 0" }
            Pause 2
            PickThree 2
            Pause 1.5
            Send 2 @("X 150")
        } else {
            Send 1 @("X 150"); Send 2 @("X 150")
        }
        Until "matched" 40 { Blaze "match: Player[12] \(host\) vs Player[12]" }
        $m = LogMatch $blazeLog "match: Player[12] \(host\) vs .*"
        Verdict "Blaze made a $Format vs $Format club game" (($m.Value -match "3v3 club game") -eq ($Format -eq "3")) $m.Value
        $sides = "nhlsideselectscreen\.big[\s\S]*onAnimateInComplete"
        Until "side select" 40 { @(1..2 | Where-Object { (LogText $_) -notmatch $sides }).Count -eq 0 }
        Shots "08_sides"
        # Set Ready, then the captain's Ready Team: A until Blaze starts the game.
        for ($try = 1; -not (Blaze "advanceGameState"); $try++) {
            if ($try -gt 8) { throw "never left side select" }
            foreach ($n in 1..2) { Send $n @("wait 1000", "A 150") }
            for ($i = 0; $i -lt 8 -and -not (Blaze "advanceGameState"); $i++) { Pause 0.5 }
        }
        Until "loaded" 90 { Blaze "All players are done loading" }
        $skip = -9
        Until "play started" 90 {
            if ($clock.Elapsed.TotalSeconds - $skip -ge 2) { foreach ($n in 1..2) { Send $n @("A") }; $skip = $clock.Elapsed.TotalSeconds }
            Blaze "game \d+: play started"
        }
        Shots "09_play"
        $moves = @{ 1 = @("LX 24000 1500", "LY 24000 1500", "A", "LX -24000 1500", "LY -24000 1500", "X", "wait 1600")
                    2 = @("LY -24000 1200", "LX -24000 1800", "X", "LY 24000 1200", "LX 24000 1800", "A", "wait 1600") }
        for ($i = 1; $i -le [Math]::Ceiling($PlaySeconds / 8); $i++) {
            foreach ($n in 1..2) { Send $n ($moves[$n] + @("shot p_10_play$i")) }
            Pause 8
        }
        Say "played $PlaySeconds s"
        Pause 2
        foreach ($n in 1..2) {
            $log = LogText $n
            Verdict "Player$n's search was $Format on $Format" (([regex]::Matches($log, "\[club-format\] club search: (\d) on") | Select-Object -Last 1).Groups[1].Value -eq $Format)
            Verdict "Player$n's match has $Format skaters a side" (($log -match "\[3v3\] session: 3 skaters a side") -eq ($Format -eq "3")) (($log -split "`n" | Where-Object { $_ -match "\[3v3\]|\[match-rules\] game" } | ForEach-Object { ($_ -replace '^.*?(\[3v3\]|\[match-rules\])', '$1').Trim() }) -join " / ")
            Verdict "Player$n's match is in the arena" ($log -notmatch "\[3v3\] stadium")
            $behind = [regex]::Matches($log, "\[sync-check\] record .*out of step|\[sync-vote\].*out of step").Count
            Verdict "Player$n stayed in step" ($behind -eq 0) "$behind line(s)"
        }
        $checked = @(1..2 | ForEach-Object { [regex]::Matches((LogText $_), "\[sync-check\] \d+ records compared, \d+ differed") | Select-Object -Last 1 } | Where-Object { $_ })
        Verdict "the copies' states were compared and none differed" ($checked.Count -and -not @($checked | Where-Object { $_.Value -notmatch ", 0 differed" })) (($checked | ForEach-Object { $_.Value }) -join "; ")
        if ($ToEnd) {
            $last = -9
            Until "the match over and both clubs' seasons counted" 240 {
                # Through the goal's replay, the intermissions and the post-game screens.
                if ($clock.Elapsed.TotalSeconds - $last -ge 3) { foreach ($n in 1..2) { Send $n @("A 100") }; $last = $clock.Elapsed.TotalSeconds }
                @(Select-String -Path $blazeLog -Pattern "EASHL season: club \d+ season 1 division 10" -ErrorAction SilentlyContinue).Count -ge 2
            }
            Shots "20_over"
            Pause 12
            Shots "21_after"
            Pause 2
            $rows = @((Sql "SELECT wins||'-'||losses||'-'||otl||' '||(season::json->>'Wins')||'-'||(season::json->>'Losses')||'-'||(season::json->>'OvertimeLosses')||' goals '||(season::json->>'GoalsFor')||'-'||(season::json->>'GoalsAgainst') FROM clubs ORDER BY wins DESC") -split "`n" | ForEach-Object { $_.Trim() })
            Verdict "both clubs' record and season count the game" ($rows.Count -eq 2 -and $rows[0] -match "^1-0-0 1-0-0 goals ([1-9]\d*)-(\d+)$" -and $rows[1] -match "^(0-1-0 0-1-0|0-0-1 0-0-1) goals \d+-[1-9]") ($rows -join " / ")
        }
        $lineups = @(1..2 | ForEach-Object { (@([regex]::Matches((LogText $_), "\[match-roster\] game id \d+ slot \d+ (team \d+:.*)") | ForEach-Object { $_.Groups[1].Value.Trim() }) | Select-Object -Last 2) -join "|" })
        Verdict "both copies built the same teams" ($lineups[0] -and $lineups[0] -eq $lineups[1])
        Verdict "nobody out of step at the relay" (-not (Blaze "DESYNC .* out of step"))
    }
    $ok = $true
} catch {
    Say "stopped: $_"
} finally {
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop | Out-Null
    foreach ($id in $pids.Values) { Stop-Process -Id $id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 2
    & (Join-Path $PgBin "pg_ctl.exe") stop -D $pgData -m fast *> $null
    if ($Lock) { Remove-Item $Lock -ErrorAction SilentlyContinue }
    Copy-Item $blazeLog, (Join-Path $repo "out\online-test\matchserver.log") $Out -ErrorAction SilentlyContinue
    foreach ($n in 1..2) {
        Copy-Item (Join-Path $ol "p$n\nhllegacy_p$n*.log") $Out -ErrorAction SilentlyContinue
        foreach ($png in Get-ChildItem (Join-Path $ol "p$n\p_*.png") -ErrorAction SilentlyContinue) {
            Move-Item $png.FullName (Join-Path $Out ("p$n" + $png.Name.Substring(1))) -Force
        }
    }
}
Verdict "run completed" $ok
$shots = @(Get-ChildItem $Out -Filter "p*.png").Count
if (-not $Hold) { Verdict "screenshots written" ($shots -ge 6) "$shots" }
$pass = -not @($verdicts | Where-Object { -not $_.pass })
Add-Content -Path $summary -Value (@("") + @($verdicts | ForEach-Object { "{0} {1}{2}" -f $(if ($_.pass) { "PASS" } else { "FAIL" }), $_.check, $(if ($_.detail) { ": $($_.detail)" } else { "" }) }) + "result: $(if ($pass) { 'PASS' } else { 'FAIL' })")
[pscustomobject]@{ format = $Format; lineup = [bool]$Lineup; pass = $pass; seconds = [int]$clock.Elapsed.TotalSeconds; checks = $verdicts } |
    ConvertTo-Json -Depth 4 | Set-Content -Encoding ascii (Join-Path $Out "result.json")
Get-Content $summary | Select-Object -Last ($verdicts.Count + 1) | Write-Host
if (-not $pass) { exit 1 }
