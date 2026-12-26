# Three humans in one Team Play lobby session, a 2 v 1 lineup, and the match must load and play.
# Starts the local servers and three copies (tools\e2e\online_test.ps1 -Otp -Count 3) and drives them
# with the scripted pads (shared/diagnostics/dev_pad.cpp): main menu > Lobby > Team Play Lobby, Player1 creates a
# session (OTP Club Rules on, the default), Players 2 and 3 join. At side select Player1's cursor
# waits on RW while Player2 readies at LW, then walks down past him to LD (no player may show in two
# rows: the side select's own row trace, NHL_APT_TRACE) and readies there, Player3 readies alone on
# the other side, both
# captains ready their teams. Then every copy must stay up, Blaze must log "All players are done
# loading" and play must start. 0.25.0 crashed a copy here every time (call to 0 / heap faults).
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\three_humans.ps1 -Out <dir> -GameRoot <game>
#   -Exe <path>      game program, relative to the repo (default: the optimized build)
#   -GameRoot <dir>  game files; its _mods must come from this checkout's tools\content\ui_patch.py
#   -Format 5|3      5 on 5 (default) or 3 on 3 (NHL_TEST_SKATERS=3: the session Player1 makes)
#   -Lock <file>     game window lock (default %TEMP%\RinkSide-game-run.lock; "" = none)
#   -PlaySeconds <n> seconds of play after the puck drops (default 45); every copy runs NHL_PROBE=1 and
#                    Players 2 and 3 must match Player1 tick for tick from kickoff (digest_p1_p*.txt)
#   -Light 0         full speed (default 1: NHL_TEST_LIGHT, 640x360 windows, lowest resolution, below normal priority)
#   -Private         Player1 makes the session Private (-PrivateDowns rows down the create screen, RIGHT)
#                    and invites Players 2 and 3 from side select (RinkSide's invite list, the left stick;
#                    the copies run -Tunnel and are friends), who wait in the main menu and accept.
#                    -PrivateDowns -1 only takes a shot of each create screen row and stops.
#   -InviteInRoom    with -Private: Players 2 and 3 wait in the lobby room (as players there do) and accept there.
#   -PlayerRoom      Player1 makes a player room (Create Room: "aaa", the first logo, Game Mode as the screen
#                    has it) and Players 2 and 3 join it from the room list before the session; -RoomPassword
#                    locks it with the password "aaa", which they type to get in.
#   -ClubRulesOff    Player1 turns OTP Club Rules off on the create screen (5 on 5 only)
#   -Picks "a,b,c"   with -ClubRulesOff: Players 1-3's Position Lock rows (Any 0, C 1 ... G 6; default "5,3,1":
#                    LD, LW, C). Every copy must also hold the same lineup (who is in which entry).
#   -P3Goalie        Club Rules on: Player3 readies at G (alone on the right) instead of C; he must be held to the goalie (18)
#   -P1RD            Club Rules on: Player1's walk stops at RD instead of LD (3 on 3 offers either D); he must be held
#                    to the RD (13)
#   -P3Left          Club Rules on: Player3 readies at C on the left side with Players 1 and 2 (three humans against a
#                    team of CPUs; the right side has no captain to ready it)
#   -P3Idle <s>      Club Rules on: Player3 moves to his row (C, or G with -P3Goalie) but never readies; the side
#                    select countdown (<s> seconds, RINKSIDE_TEST_READY_COUNTDOWN) runs out and the game places him
#                    (as a player who joined at the end). (Pressing nothing at all leaves him out of the match.)
#                    He must be held to the player of the row he was placed at (his "[lineup] pick" line).
#   -Sides "L,L,R"   with -ClubRulesOff: Players 1-3's sides at side select (L or R; default L,L,R).
#                    With -ClubRulesOff every human who picked a position must play it on whatever line is
#                    out (online/client/match/team_play_lines.cpp FollowLines; reports: 2026-12-02 humans sat on the bench while
#                    their first-line player's line was off, 2026-12-14 kept on every line they played the
#                    game tired and sat out their penalties). From the "[lines] ice:" and "[lines] follow:"
#                    traces (NHL_3V3_TRACE=1): the hold moves at least once, the held player is on in every
#                    full-strength snapshot but at most 2 in a row (a change on the fly), each player the
#                    hold moves to gets the human's controller, in live play too (NHL_TEST_LINE_CHANGE
#                    changes lines on the fly), every copy moves the same holds, nobody is on twice, and
#                    some team with a human went through three skater groups. Idle pads
#                    make no icing or offside, so test minors (NHL_3V3_TEST_DELAYED) bring the whistles:
#                    the first lands at the 1st period's end, so use -PlaySeconds 480 to reach the 2nd.
#   -OnlyP1Skips     only Player1 presses A through the pre-game story and presentation; Players 2 and 3
#                    watch them to the end. Only Player1's copy may log "skipped here". Without this
#                    switch all three skip. Either way no stoppage after the opening faceoff may wait for
#                    the story barrier's 30 s fallback.
#   -SkipStoppages   during -PlaySeconds every copy presses A every 2 s, as players skip replays and
#                    stories (needed to reproduce the 0.31.5 stoppage freeze; idle pads skip nothing).
#                    With -OnlyP1Skips only Player1 presses.
#   -VoteKick yes|no|other  15 s into play Player1 types "/kick Player3" in chat (online/client/match/vote_kick.h). A vote
#                    stays inside one team, so yes/no put all three on one side (Club Rules off, -Sides
#                    "L,L,L" unless given); Player2, the only other voter, answers (NHL_VOTE_KICK_AUTO).
#                    yes: Blaze and the relay must drop Player3, whose copy must say it was voted out, and
#                    Players 1 and 2 must play on identical. no: the vote must fail and Player3 must stay in
#                    the match. other: the 2 v 1 lineup, Player3 is on the other team: Blaze must refuse the
#                    vote and no copy may see one.
#   -Forfeit yes|no|solo  15 s into play a forfeit vote (online/client/match/forfeit.h; NHL_FORFEIT_TEST=1 skips the period and
#                    score checks), in the 2 v 1 lineup. yes/no: Player1 types "/forfeit" and Player2, his
#                    teammate, answers (NHL_FORFEIT_AUTO); Player3, on the other team, must never see the vote.
#                    yes: Blaze must pass it and every copy say who forfeited (Players 1 and 2 lost, Player3
#                    won). no: the vote must fail. solo: Player3, alone on his team, types it: it passes at
#                    once and Players 1 and 2 win. pause: as yes, but Player1 starts it from the pause menu
#                    (START, DOWN to Forfeit between Resume and Exit, A, UP to Yes in the confirm, A), a shot at each step.
#   -Afk 2|3         Player2 or Player3 lets go of the controller once play is live, the others play on
#                    (online/client/match/afk_kick.h; -AfkSeconds <s>, default 30, is the limit players have 120 s of):
#                    only that player is warned, then taken out, and told why; the others are told, stay in the match and
#                    stay identical. -Database <conn>: PostgreSQL for Blaze; tools\e2e\afk_kick.ps1 checks the loss there.
#   -MatchCount <n>    n matches in a row from the same room: after each but the last, everyone quits from the
#                    pause menu, is back in the room, and Player1 makes the next session (as room groups do).
#   -Waiting         the waiting list (online/client/match/waiting_players.h): implies -OnlyP1Skips. While Player1 waits on the
#                    pre-game story he skipped, every copy must list Player2 and Player3 (not Player1) as
#                    "waiting to skip". Periods are 30 s on the game clock (NHL_TEST_PERIOD_SECONDS); at the
#                    1st period's end Player1, then Player2, then Player3 press A through the story and the
#                    intermission (Team Play's START menu is a personal pause: only the intermission waits
#                    for everyone). A copy lists who has not continued once its own player has: Player1's
#                    must list Player2 and Player3, then Player3, then nobody; Player2's Player3, then nobody;
#                    Player3's nothing. Play must go on identical. Window shots p<N>_win_waiting_*.png.
# Each copy's first-faceoff lineup must put everyone at the position they readied at
# (online/client/lobby/lobby_positions.cpp; players reported picking C and playing goalie).
# <Out>\summary.txt ends with PASS/FAIL per check; screenshots and logs land in <Out>.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$GameRoot = "",
    [ValidateSet("5", "3")][string]$Format = "5",
    [string]$Lock = (& "$PSScriptRoot\rig\default_lock.ps1"),
    [int]$Budget = 420,
    [int]$Light = 1,
    [int]$PlaySeconds = 45,
    [switch]$Private,
    [int]$PrivateDowns = -1,
    [switch]$InviteInRoom,
    [string]$RoomProbe = "",
    [switch]$PlayerRoom,
    [switch]$RoomPassword,
    [int]$MatchCount = 1,
    [switch]$OnlyP1Skips,
    [switch]$SkipStoppages,
    [switch]$Waiting,
    [switch]$ClubRulesOff,
    [switch]$P3Goalie,
    [switch]$P1RD,
    [switch]$P3Left,
    [int]$P3Idle = 0,
    [string]$Picks = "5,3,1",
    [string]$Sides = "L,L,R",
    [ValidateSet("", "yes", "no", "other")][string]$VoteKick = "",
    [ValidateSet("", "yes", "no", "solo", "pause")][string]$Forfeit = "",
    [ValidateSet(0, 2, 3)][int]$Afk = 0,
    [ValidateRange(20, 600)][int]$AfkSeconds = 30,
    [string]$Database = ""
)
$ErrorActionPreference = "Stop"
if ($Waiting) { $OnlyP1Skips = $true }
# A vote kick is inside one team: a passing or failing vote needs Player3 on Players 1 and 2's side.
if ($VoteKick -in "yes", "no") { $ClubRulesOff = $true; if (-not $PSBoundParameters.ContainsKey("Sides")) { $Sides = "L,L,L" } }
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ol = Join-Path $repo "out\online-local"
$blazeLog = Join-Path $repo "out\online-test\blaze\blaze.log"
if (-not $GameRoot) { $GameRoot = Join-Path (Split-Path (Join-Path $repo $Exe)) "game" }
$GameRoot = (Resolve-Path $GameRoot -ErrorAction Stop).Path   # the copies start in their own folders
New-Item -ItemType Directory -Force $Out | Out-Null
. (Join-Path $PSScriptRoot "logscan.ps1")
$summary = Join-Path $Out "summary.txt"
$clock = [Diagnostics.Stopwatch]::StartNew()
function Say([string]$s) {
    $line = "[three-humans {0,4}s] {1}" -f [int]$clock.Elapsed.TotalSeconds, $s
    Write-Host $line; Add-Content -Path $summary -Value $line
}
$verdicts = @()
function Verdict([string]$what, $pass, [string]$detail = "") {
    $script:verdicts += "{0} {1}{2}" -f $(if ([bool]$pass) { "PASS" } else { "FAIL" }), $what, $(if ($detail) { ": $detail" } else { "" })
}
function LogOf([int]$n) { Join-Path $ol "p$n\nhllegacy_p$n.log" }
function LogSize([int]$n) { try { (Get-Item (LogOf $n) -ErrorAction Stop).Length } catch { 0 } }
# The game's log rotates at 5 MB (nhllegacy_pN.log > .1.log > .2.log ...), which the UI trace reaches in
# a long match: $from is then an offset in the oldest rotated file, followed by every newer one whole.
function LogFrom([int]$n, [long]$from) {
    # Only this run's: an older run's rotated log read as this one's let stale lines pass the waits.
    $rotated = @(Get-ChildItem (Join-Path $ol "p$n") -Filter "nhllegacy_p$n.*.log" -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -ge $script:runStart } | Sort-Object { [int]($_.Name -replace '^.*\.(\d+)\.log$', '$1') } -Descending | ForEach-Object { $_.FullName })
    $text = ""
    foreach ($file in $rotated + @(LogOf $n)) {
        try {
            $fs = [IO.File]::Open($file, "Open", "Read", "ReadWrite, Delete")
            try { $null = $fs.Seek([Math]::Min($from, $fs.Length), "Begin"); $text += (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() }
        } catch { }
        $from = 0
    }
    $text
}
# The game empties the pad file as it reads it: append with sharing, retry while it is busy.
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
function Pause([double]$s) {
    if ($clock.Elapsed.TotalSeconds -ge $Budget) { throw "over the $Budget s budget" }
    Start-Sleep -Milliseconds ([int]($s * 1000))
}
function Blaze([string]$pattern) { [bool](LogMatch $blazeLog $pattern) }
function Draws([int]$n) { $m = LogMatch (LogOf $n) "draws/frame=(\d+)" -Last; if ($m) { [int]$m.Groups[1].Value } else { 0 } }
function Until([string]$what, [int]$max, [scriptblock]$cond) {
    $end = $clock.Elapsed.TotalSeconds + $max
    while (-not (& $cond)) {
        if ($clock.Elapsed.TotalSeconds -ge $end) { Shots "99_stuck"; throw "no $what after $max s" }
        Pause 0.5
    }
    Say $what
}
function Go([string]$what, [int[]]$who, [string[]]$press, [string]$until, [int]$max = 30) {
    $from = @{}
    foreach ($n in $who) { $from[$n] = LogSize $n; Send $n $press }
    Until $what $max { @($who | Where-Object { (LogFrom $_ $from[$_]) -notmatch $until }).Count -eq 0 }
}
# Presses $button until the copy's log shows $handled (an early press can be dropped).
function Press([int[]]$who, [string]$button, [string]$handled) {
    foreach ($n in $who) {
        for ($try = 1; ; $try++) {
            $from = LogSize $n
            Send $n @($button)
            $end = $clock.Elapsed.TotalSeconds + 0.8
            while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $from) -notmatch $handled) { Start-Sleep -Milliseconds 100 }
            if ((LogFrom $n $from) -match $handled) { break }
            if ($try -ge 10) { throw "Player$n never took $button" }
        }
    }
}
# What a copy's window shows, RinkSide's overlay (the vote kick panel) included: the pad's "shot"
# has only the game's own picture. <Out>\p<N>_win_<name>.png
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class ThWin {
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
$shotMisses = New-Object System.Collections.Generic.List[string]
function WindowShots([string]$name) {
    foreach ($n in 1..3) {
        try {
            $h = (Get-Process -Id $pids[$n] -ErrorAction Stop).MainWindowHandle
            $r = New-Object ThWin+RECT
            if ($h -eq 0 -or -not [ThWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { throw "no window (handle $h, width $($r.R))" }
            $bmp = New-Object Drawing.Bitmap $r.R, $r.B
            $g = [Drawing.Graphics]::FromImage($bmp)
            $dc = $g.GetHdc()
            [ThWin]::PrintWindow($h, $dc, 3) | Out-Null
            $g.ReleaseHdc($dc); $g.Dispose()
            $bmp.Save((Join-Path (Resolve-Path $Out).Path "p$($n)_win_$name.png")); $bmp.Dispose()  # GDI+ resolves relative paths from the process cwd
        } catch { $shotMisses.Add("p$($n)_win_$name ($($_.Exception.Message))"); Say "window shot p$($n)_win_$name failed: $($_.Exception.Message)" }
    }
}
function Shots([string]$name) { foreach ($n in 1..3) { Send $n @("shot p_$name") } }
function Down { @(1..3 | Where-Object { (LogMatch (LogOf $_) "\[FATAL\]") -or -not (Get-Process -Id $pids[$_] -ErrorAction SilentlyContinue) }) }

if ($Lock) {
    # Its folder first (otherwise every attempt fails as if held), and a deadline: a rig that
    # crashed leaves the file behind.
    if (Split-Path $Lock) { New-Item -ItemType Directory -Force (Split-Path $Lock) | Out-Null }
    $lockEnd = (Get-Date).AddHours(2)
    while ($true) {
        try { New-Item -ItemType File $Lock -ErrorAction Stop | Out-Null; break }
        catch {
            if ((Get-Date) -gt $lockEnd) { throw "lock $Lock held for 2 h (delete it if no rig runs)" }
            Write-Host "[three-humans] waiting for $Lock"; Start-Sleep -Seconds 15
        }
    }
}
function BlazeCount([string]$pattern) { @(Select-String -Path $blazeLog -Pattern $pattern -ErrorAction SilentlyContinue).Count }
# -MatchCount: every copy leaves the match from the online pause menu (Resume Game, Exit; Exit asks
# "quit the current game?", No highlighted: UP, A) and is back in the room the session came from.
function LeaveMatchAll {
    $back = @{}
    foreach ($n in 1..3) {
        $back[$n] = LogSize $n
        for ($try = 1; ; $try++) {
            # A tap, as otp_match.ps1 does (a 400 ms hold never opened the online pause menu in a
            # match, 2026-11-23), and again until the menu shows. A stoppage as a player pauses makes
            # it the game's shared pause instead (full pause screen for both teams, ~30 s, the menu
            # never opens): wait that out and try again.
            $at = LogSize $n
            $menu = "\[asset-open\] \S*\\limitedpausemenu\.big|Flow menu change: true"
            $shared = "Handle_OnlineOverlay :: sAction = SHOW sData = 1\|"
            for ($press = 1; (LogFrom $n $at) -notmatch $menu; $press++) {
                if ($press -gt 6) { Shots "99_stuck"; throw "Player$n's pause menu never opened" }
                if ((LogFrom $n $at) -match $shared) {
                    Say "a stoppage made it the shared pause: waiting it out"
                    Until "the shared pause ended" 45 { (LogFrom $n $at) -match "$shared[\s\S]*Handle_OnlineOverlay :: sAction = HIDE" }
                    Pause 3
                    $at = LogSize $n
                }
                Send $n @("START", "wait 1500", "shot p_05_pause_$press")
                Pause 4
            }
            Say "Player$n in the pause menu"
            $at = LogSize $n
            Send $n @("wait 1000", "DOWN", "wait 500", "A")
            $end = $clock.Elapsed.TotalSeconds + 4
            while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $at) -notmatch "Flow popup change: true") { Pause 0.25 }
            if ((LogFrom $n $at) -match "Flow popup change: true") { break }
            if ($try -ge 3) { Shots "99_stuck"; throw "Player$n never reached the quit prompt" }
        }
        Send $n @("wait 500", "UP", "wait 400", "A")
        Pause 2
    }
    Until "everyone back in the room" 90 { @(1..3 | Where-Object { (LogFrom $_ $back[$_]) -notmatch "\[asset-open\] \S*\\lobby\\room\.big[\s\S]*onAnimateInComplete" }).Count -eq 0 }
    Shots "05_back_in_room"
    Pause 3
}
$script:runStart = Get-Date
Set-Content -Path $summary -Value ("three_humans.ps1 -Format {0} at {1:yyyy-MM-dd HH:mm:ss}, exe {2}, game {3}" -f $Format, $script:runStart, $Exe, $GameRoot)
$ok = $false
$pids = @{}
try {
    foreach ($n in 1..3) { Remove-Item (Join-Path $ol "p$n\*.png"), (Join-Path $ol "p$n\probe_digest_*.csv"), (LogOf $n), (Join-Path $ol "p$n\nhllegacy_p$n.*.log") -ErrorAction SilentlyContinue }
    $env:NHL_FPS_CAP = "60"
    $env:NHL_APT_TRACE = "1"   # the menu gates and the side select's row trace
    $env:NHL_FAST_BOOT = "4"
    $env:NHL_LOG_ASSET_OPENS = "1"   # the screens the steps wait for
    # The game's own screens, as players have them; -PlayerRoom drives the RinkSide full-screen room
    # editor (opt-in, F1 > Graphics > Menu). 0 too: the exe folder's ini may have it on.
    $env:NHL_FULLSCREEN_MENU = if ($PlayerRoom) { "1" } else { "0" }
    $env:NHL_TEST_LIGHT = "$Light"   # lighter copies (tools\e2e\online_local.ps1)
    $env:NHL_LIVE_SCORE_LOG = "1"    # "[live-score]" lines: the period must never go back
    $env:NHL_PROBE = "1"             # per-tick digests: the copies must stay identical
    if ($ClubRulesOff) {
        $env:NHL_3V3_TRACE = "1"   # "[lines] ice:" / "follow:" lines: humans follow their position
        # Whistles, so the game picks new lines: without one a period is a single shift (no icing or
        # offside with idle pads). Delayed minors in live play on roster 12, a CPU skater (the humans
        # are held to first-line players, 0, 3 and 7 for this rig's teams), alternating teams.
        $env:NHL_3V3_TEST_DELAYED = "1"
        $env:NHL_3V3_TEST_PENALTIES = "010101"
        $env:NHL_3V3_TEST_ROSTER = "12"
        # Changes on the fly: idle pads never make the game change a line in live play, where a human
        # whose player reached the bench kept playing him there until the next whistle (2026-12-17
        # report). Every 1200 A ticks of live play each held human's player reaches the bench in a
        # change on the fly (online/client/match/team_play_lines.cpp TestLineChange).
        $env:NHL_TEST_LINE_CHANGE = "1200"
    }
    if ($P3Idle) { $env:RINKSIDE_TEST_READY_COUNTDOWN = "$P3Idle" }   # Blaze's side select countdown (tools\e2e\online_test.ps1)
    if ($Format -eq "3") { $env:NHL_TEST_SKATERS = "3" }
    if ($Waiting) { $env:NHL_TEST_PERIOD_SECONDS = "30" }   # an intermission soon into play   # only Player1 makes a session
    # Player2 answers Player1's vote 8 s after it comes in (Player3 is its target), so the panel can be captured.
    # -VoteKick other: they would answer yes, so a vote that reached the other team would show.
    if ($VoteKick) { $env:NHL_VOTE_KICK_AUTO = "$(if ($VoteKick -eq 'other') { 'yes' } else { $VoteKick }):8" }
    # Player2 answers Player1's forfeit vote 8 s after it comes in, so the panel can be captured.
    if ($Forfeit) { $env:NHL_FORFEIT_TEST = "1"; $env:NHL_FORFEIT_AUTO = "$(if ($Forfeit -in 'solo', 'pause') { 'yes' } else { $Forfeit }):8" }
    if ($Afk) { $env:NHL_AFK_SECONDS = "$AfkSeconds" } else { Remove-Item Env:NHL_AFK_SECONDS -ErrorAction SilentlyContinue }
    & (Join-Path $PSScriptRoot "online_test.ps1") -Otp -Count 3 -Exe $Exe -GameRoot $GameRoot -Tunnel:$Private -Database $Database | Out-Null
    foreach ($p in Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'") {
        foreach ($n in 1..3) { if ($p.CommandLine -like "*online-local\p$n\user*") { $pids[$n] = $p.ProcessId } }
    }
    Say "started"
    if ($Private) {   # Player1 befriends Players 2 and 3 (a request each way makes them friends)
        $api = "http://127.0.0.1:8470"
        foreach ($pair in @(@("Player1", "Player2"), @("Player2", "Player1"), @("Player1", "Player3"), @("Player3", "Player1"))) {
            $token = (Invoke-RestMethod "$api/api/login" -Method Post -ContentType "application/json" -Body (@{ username = $pair[0]; password = "online-test" } | ConvertTo-Json)).token
            $r = Invoke-RestMethod "$api/api/friends" -Method Post -Headers @{ Authorization = "Bearer $token" } -ContentType "application/json" -Body (@{ username = $pair[1] } | ConvertTo-Json)
            Say "$($pair[0]) befriends $($pair[1]): $($r.status)"
        }
    }
    # A at the language picker until the legal screen, then START at the title (its draw count).
    $last = @{ 1 = -9; 2 = -9; 3 = -9 }
    Until "past the title" 150 {
        foreach ($n in 1..3) {
            if (-not (LogMatch (LogOf $n) "\[db-open\] db\\nhlng\.db")) { Send $n @("A 100"); continue }
            $d = Draws $n
            if ($d -ge 55 -and $d -lt 85 -and $clock.Elapsed.TotalSeconds - $last[$n] -ge 3) { Send $n @("START"); $last[$n] = $clock.Elapsed.TotalSeconds }
        }
        @(1..3 | Where-Object { (Draws $_) -lt 85 }).Count -eq 0
    }
    # A fresh profile first walks the game's own first-run screens (Select Experience, ...): A through them.
    $firstRun = @{ 1 = -9; 2 = -9; 3 = -9 }
    Until "all signed in" 120 {
        foreach ($n in 1..3) {
            if ((Blaze "Player$($n): logged in") -or -not (LogMatch (LogOf $n) "selectexperience\.big")) { continue }
            if ($clock.Elapsed.TotalSeconds - $firstRun[$n] -ge 3) { Send $n @("A"); $firstRun[$n] = $clock.Elapsed.TotalSeconds }
        }
        @(1..3 | Where-Object { -not (Blaze "Player$($_): logged in") }).Count -eq 0
    }
    Until "all in the main menu" 30 { @(1..3 | Where-Object { (LogFrom $_ 0) -notmatch "WelcomeBackScreen::_OnContinue[\s\S]*Flow menu change: true" }).Count -eq 0 }
    Pause 2   # Flow announces the screen before its intro accepts the first DOWN.
    # Main menu: Y opens the room list directly (as tools/e2e/otp_match.ps1 ToRoom does) > Team Play Lobby (the first room).
    # -Private: Players 2 and 3 wait in the main menu for Player1's invites.
    # -InviteInRoom: they wait in the room instead, as players in a lobby room do.
    $toLobby = if ($Private -and -not $InviteInRoom) { @(1) } else { @(1, 2, 3) }
    Go "the room list" $toLobby @("wait 1200", "Y") "\[asset-open\] \S*\\roomlistscreen\.big[\s\S]*onAnimateInComplete"
    if ($RoomProbe) {   # shots of the room list and what its buttons open, then stop
        Send 1 @("wait 1500", "shot p_00_rooms")
        $i = 0
        foreach ($b in $RoomProbe -split ",") { $i++; Send 1 @($b, "wait 3000", ("shot p_00_{0:D2}_{1}" -f $i, ($b -replace ' ', '_'))) }
        Pause (5 + 3.5 * @($RoomProbe -split ",").Count)
        throw "room list probed ($RoomProbe)"
    }
    if ($PlayerRoom) {
        # The full-screen room editor starts on a. START advances, then submits.
        $create = @("wait 1000","Y","wait 2500","A","wait 400","A","wait 400","A","wait 400","START","wait 500")
        if ($RoomPassword) { $create += @("A","wait 400","A","wait 400","A","wait 400") }
        $create += @("shot p_00_create_room","START")
        Send 1 $create
        Until "Player1's room" 90 { (Blaze "Player1: createRoom") -and (LogFrom 1 0) -match "\[asset-open\] \S*\\lobby\\room\.big[\s\S]*onAnimateInComplete" }
        Say ("room: " + (LogMatch $blazeLog "Player1: createRoom .*" -Last).Value)
        # Players 2 and 3: the room list (the Team Play Lobby, then Player Rooms: aaa), A, the password.
        $join = @("wait 2000", "DOWN", "wait 1200", "shot p_00_room_list", "A", "wait 2500")
        if ($RoomPassword) { $join += @("shot p_00_password", "A", "wait 600", "A", "wait 600", "A", "wait 600", "START") }
        foreach ($n in 2, 3) {
            Send $n $join
            Until "Player$n in Player1's room" 60 { (Blaze "Player$($n) joined") -and (LogFrom $n 0) -match "\[asset-open\] \S*\\lobby\\room\.big[\s\S]*onAnimateInComplete" }
        }
    } else {
        Go "in the room" $toLobby @("wait 1500", "A") "\[asset-open\] \S*\\lobby\\room\.big[\s\S]*onAnimateInComplete"
    }
    for ($match = 1; $match -le $MatchCount; $match++) {
    $blazeLoaded = @(Select-String -Path $blazeLog -Pattern "All players are done loading" -ErrorAction SilentlyContinue).Count
    $mFrom = @{ 1 = (LogSize 1); 2 = (LogSize 2); 3 = (LogSize 3) }
    if ($MatchCount -gt 1) { Say "match $match" }
        $from = @{ 1 = (LogSize 1); 2 = (LogSize 2); 3 = (LogSize 3) }
        Go "Player1's create session screen" 1 @("X") "\[asset-open\] \S*\\createsessionscreen\.big[\s\S]*onAnimateInComplete"
        if ($Private -and $PrivateDowns -lt 0) {   # a shot of each row, then stop
            Send 1 @("wait 1000", "shot p_01_create_00")
            for ($i = 1; $i -le 14; $i++) { Send 1 @("DOWN", "wait 1200", ("shot p_01_create_{0:D2}" -f $i)) }
            Pause 25
            throw "create screen rows shot (-PrivateDowns -1)"
        }
        if ($Private) {   # PrivateDowns rows down, RIGHT (Private on), back up to the top
            Send 1 @("wait 1000")
            for ($i = 0; $i -lt $PrivateDowns; $i++) { Send 1 @("DOWN", "wait 900") }
            Send 1 @("RIGHT", "wait 1200", "shot p_01_create_private")
            for ($i = 0; $i -lt $PrivateDowns; $i++) { Send 1 @("UP", "wait 900") }
            Pause (3 + 1.9 * $PrivateDowns)
        }
        if ($ClubRulesOff) {
            # OTP Club Rules (the "Use EASHL Player" row) to Off, steered by the screen's own trace: the
            # screen keeps the last session's settings and RIGHT cycles the value, so counted presses
            # (5 DOWN, 1 RIGHT) left Club Rules on whenever a press dropped or the last run had it off.
            Send 1 @("wait 1000")
            # Each press waits for its own trace line (the log lags the screen): the last highlighted
            # row, then the last Club Rules value (shown on highlight, set by RIGHT).
            $rows = { [regex]::Matches((LogFrom 1 $from[1]), "(?m)\] highlightRow: row\.txtSetting\.text = ([^,]+),") | ForEach-Object { $_.Groups[1].Value } }
            $values = { [regex]::Matches((LogFrom 1 $from[1]), "(?:settingId = CLBRULE, settingValue|setting ID = CLBRULE, new value) = (\d+)") | ForEach-Object { $_.Groups[1].Value } }
            $press = { param($key, $seen)
                $was = @(& $seen).Count
                Send 1 @($key)
                for ($w = 0; @(& $seen).Count -le $was -and $w -lt 20; $w++) { Start-Sleep -Milliseconds 250 }
            }
            for ($i = 0; @(& $rows)[-1] -ne "Use EASHL Player"; $i++) {
                if ($i -ge 10) { throw "create screen: never highlighted Use EASHL Player (at $(@(& $rows)[-1]))" }
                & $press "DOWN" $rows
            }
            for ($i = 0; @(& $values)[-1] -ne "0"; $i++) {
                if ($i -ge 4) { throw "create screen: Club Rules never Off (last $(@(& $values)[-1]))" }
                & $press "RIGHT" $values
            }
            Send 1 @("shot p_01_create_clubrules")
            Say "Club Rules Off on the create screen"
            Pause 1
        }
        Send 1 @("shot p_01_create", "wait 300", "A")
        Until "session created" 30 { (BlazeCount "Player1: (createGame|resetDedicatedServer)") -ge $match }
        if ($Private) {
            $create = LogMatch $blazeLog "Player1: (createGame|resetDedicatedServer) \(.*" -Last
            Verdict "the session is private (not OpenToBrowsing)" ($create -and $create.Value -notmatch "OpenToBrowsing") $(if ($create) { $create.Value })
            Until "Player1 at side select" 40 { (LogFrom 1 $from[1]) -match "\[asset-open\] \S*\\nhlsideselectscreen\.big[\s\S]*onAnimateInComplete" }
            $f1 = LogSize 1; $f2 = LogSize 2; $f3 = LogSize 3
            Send 1 @("wait 1500", "LS 300")
            Until "Player1's invite list" 15 { (LogFrom 1 $f1) -match "\[online\] invite friends" }
            Pause 3   # the friends load
            Send 1 @("shot p_01_invite_list", "A 300", "wait 1500", "DOWN 300", "wait 800", "A 300", "wait 1500", "shot p_01_invited")
            Until "Player1's two invites delivered" 20 { [regex]::Matches((LogFrom 1 $f1), "\[online\] invite to [0-9A-F]+: delivered").Count -ge 2 }
            Send 1 @("wait 500", "B")   # close the list
            foreach ($n in 2, 3) {
                $fn = if ($n -eq 2) { $f2 } else { $f3 }
                Until "Player$n got the invite" 20 { (LogFrom $n $fn) -match "\[online\] Player1 invited you" }
                Send $n @("shot p_01_invite", "accept")
                Until "Player$n joined" 60 { Blaze "Player$($n): connection to Player$($n) CONNECTED" }
            }
        }
        foreach ($n in $(if ($Private) { @() } else { @(2, 3) })) {
            if ($PlayerRoom) {   # session grid > confirm
                Go "Player$n's join prompt" $n @("wait 2000", "A") "Flow popup change: true"
                Send $n @("A")
            } else {   # the room's list starts on Player1 (sorted by name): his actions > Join Game Session > confirm
                Go "Player$n's list of Player1's actions" $n @("wait 2000", "A 150") "\[asset-open\] \S*\\actionpopup\.big"
                Pause 1.5
                Go "Player$n's join prompt" $n @("A 150") "Flow popup change: true"
                Pause 1
                Send $n @("A 150")
            }
            Until "Player$n joined" 30 { (BlazeCount "Player$($n): connection to Player$($n) CONNECTED") -ge $match }
        }
        Until "all at side select" 40 { @(1..3 | Where-Object { (LogFrom $_ $from[$_]) -notmatch "\[asset-open\] \S*\\nhlsideselectscreen\.big[\s\S]*onAnimateInComplete" }).Count -eq 0 }
        if ($Format -eq "3") { Verdict "the session is 3 on 3" ((LogFrom 1 0) -match "\[3v3\] session: 3 skaters") }
        # Player1's cursor goes to RW; then Player2 readies at LW (C, down twice) and captains the left
        # side; then Player1 walks down past him to LD. After each step Player1's side must show it once
        # (0.25.0 left it on RW too: the same player in two rows).
        if ($ClubRulesOff) {
            # Club Rules off: the side select only picks sides (-Sides; by default Players 1 and 2 left,
            # Player3 right), the captains ready the teams, then each picks a position on Position Lock,
            # whose rows start with Any (-Picks; by default Player1 LD, Player2 LW, Player3 C).
            $sideOf = @($Sides -split "," | ForEach-Object { if ($_ -eq "R") { "RIGHT" } else { "LEFT" } })
            Send 1 @($sideOf[0], "wait 1500", "A"); Pause 2; Send 2 @($sideOf[1], "wait 1500", "A"); Send 3 @($sideOf[2], "wait 1500", "A")
            Pause 4
            Shots "02_sides"
            $pl = @{ 1 = (LogSize 1); 2 = (LogSize 2); 3 = (LogSize 3) }
            for ($try = 1; @(1..3 | Where-Object { -not (LogMatch (LogOf $_) "nhlposlockscreen\.big") }).Count; $try++) {
                if ($try -gt 20) { Shots "99_stuck"; Pause 2; throw "never reached Position Lock" }
                Pause 4
                # (no presses: an A that lands on Position Lock readies the player at Any)
            }
            Say "all at Position Lock"
            Pause 3
            $rowsOf = @($Picks -split "," | ForEach-Object { [int]$_ })
            $pickRow = @{ 1 = $rowsOf[0]; 2 = $rowsOf[1]; 3 = $rowsOf[2] }
            foreach ($n in 1..3) {
                $m = @("wait 500")
                for ($i = 0; $i -lt $pickRow[$n]; $i++) { $m += @("DOWN", "wait 1000") }
                Send $n ($m + @("shot p_03_poslock_pick", "A"))
            }
            Pause 10
            Shots "03_lineup"
            Say "Position Lock rows (Any 0, C 1 ... G 6): Player1 $($pickRow[1]), Player2 $($pickRow[2]), Player3 $($pickRow[3])"
        } else {
            $p1 = LogSize 1
            Send 1 @("LEFT", "wait 1500")
            Pause 2
            $rows = @(); $twice = @()
            function Step([int]$i) {
                $at = LogSize 1
                Send 1 @("DOWN")
                Pause 1.5
                $text = LogFrom 1 $at
                $sel = [regex]::Matches($text, "m_highlightedrow = (\d+)")
                $row = if ($sel.Count) { [int]$sel[$sel.Count - 1].Groups[1].Value } else { -1 }
                $script:rows += $row
                # The first six rows the step redraws are its side's, C to G.
                $names = @([regex]::Matches($text, "_UpdateHeadset (\S+)") | Select-Object -First 6 | ForEach-Object { $_.Groups[1].Value })
                if (@($names | Where-Object { $_ -eq "Player1" }).Count -gt 1) { $script:twice += "after step $i rows: $($names -join ' ')" }
                $row
            }
            $null = Step 1
            # -ClubRulesOff: the side lists "Any" first, so every position is one row further down.
            $any = if ($ClubRulesOff) { 1 } else { 0 }
            $p2Moves = @("LEFT", "wait 1500", "DOWN", "wait 1200", "DOWN", "wait 1200")
            if ($any) { $p2Moves += @("DOWN", "wait 1200") }
            Send 2 ($p2Moves + @("shot p_02_p2_pick", "A"))
            Until "Player2 ready at LW" 15 { (LogFrom 1 $from[1]) -match "data = P=\d+;USER_NAME=Player2" }
            $p1Row = if ($P1RD) { 3 } else { 4 }   # RD, LD
            for ($i = 2; $i -le 5; $i++) { if ((Step $i) -eq $p1Row + $any) { break } }
            Send 1 @("shot p_02_walk", "wait 300", "A")
            # RW, then RD (LW is taken), then LD; RD is the stop with -P1RD
            $expected = if ($P1RD) { "1 3" } else { "1 3 4" }
            if (-not $any) { Verdict "Player1's walk RW > LD ($expected)" (($rows -join " ") -eq $expected) "rows $($rows -join ' ')" } else { Say "Player1's walk rows: $($rows -join ' ')" }
            Verdict "no player in two rows of Player1's side select" ($twice.Count -eq 0) ($twice -join "; ")
            Until "Player1 ready at $(if ($P1RD) { 'RD' } else { 'LD' })" 15 { (LogFrom 1 $p1) -match "data = P=\d+;USER_NAME=Player1" }
            $p3Down = if ($P3Goalie) { 5 + $any } elseif ($any) { 1 } else { 0 }   # C, or G (the side's last row)
            $p3Moves = @($(if ($P3Left) { "LEFT" } else { "RIGHT" }), "wait 1500"); for ($i = 0; $i -lt $p3Down; $i++) { $p3Moves += @("DOWN", "wait 1200") }
            Send 3 ($p3Moves + @("shot p_02_p3_pick") + $(if ($P3Idle) { @() } else { @("A") }))   # -P3Idle: no Ready
            Pause (3 + 1.2 * $p3Down)   # Player3 readies only after his DOWNs; a Ready Team before that is ignored
            Shots "03_lineup"
            Send 2 @("A"); if (-not $P3Idle -and -not $P3Left) { Send 3 @("A") }   # captains: Ready Team
            Say ("lineup {0} (Player2 LW, Player1 {1}{2} Player3 {3}), captains ready" -f $(if ($P3Left) { "3 v 0" } else { "2 v 1" }),
                $(if ($P1RD) { "RD" } else { "LD" }), $(if ($P3Left) { "," } else { ";" }), $(if ($P3Goalie) { "G" } else { "C" }))
        }
        # With a single voter the full presentation runs. Low-resource copies can
        # render it below realtime, so give that case more time without advancing it.
        $end = $clock.Elapsed.TotalSeconds + $(if ($OnlyP1Skips) { 360 } else { 150 }); $skip = 0; $loaded = $false; $played = $false
        $waitShot = $false
        while ($clock.Elapsed.TotalSeconds -lt $end) {
            $down = Down
            if ($down.Count) { Say "Player$($down -join ', Player') down"; break }
            if (-not $loaded -and @(Select-String -Path $blazeLog -Pattern "All players are done loading" -ErrorAction SilentlyContinue).Count -gt $blazeLoaded) { $loaded = $true; Say "All players are done loading" }
            
            # A skips the intro, but only on copies not yet at their first faceoff (online/client/lobby/lobby_positions.cpp
            # logs it): presses after that open the pause menu, and one run walked into a mutual quit.
            $onIce = @(1..3 | Where-Object { (LogFrom $_ $mFrom[$_]) -match "\[lineup\] first faceoff" })
            if ($loaded -and $onIce.Count -eq 3) { $played = $true; Say "play started (every copy at its first faceoff)"; break }
            if ($loaded -and $clock.Elapsed.TotalSeconds - $skip -ge 2) { foreach ($n in $(if ($OnlyP1Skips) { @(1) } else { 1..3 })) { if ($onIce -notcontains $n) { Send $n @("A") } }; $skip = $clock.Elapsed.TotalSeconds }
            # -Waiting: Player1 skipped and waits for the others: the list is up (shown after 0.75 s).
            if ($Waiting -and -not $waitShot -and (LogFrom 1 $mFrom[1]) -match "\[waiting\] skip: waiting for \d+=Player2 \d+=Player3 \(") {
                Start-Sleep -Seconds 2; WindowShots "waiting_skip"; $waitShot = $true; Say "waiting-to-skip shots taken"
            }
            Pause 1
        }
        # Faceoff entry precedes the puck drop. Slow rendering can spend the
        # entire old play budget in that countdown, yielding no live samples.
        $live = $false
        if ($played) {
            $liveEnd = [Math]::Min($Budget - $PlaySeconds - 5, $clock.Elapsed.TotalSeconds + 180)
            while ($clock.Elapsed.TotalSeconds -lt $liveEnd -and -not (Down).Count) {
                $live = @(1..3 | Where-Object { (LogFrom $_ $mFrom[$_]) -notmatch '\[probe\] live play started' }).Count -eq 0
                if ($live) { Say "live play started on every copy"; break }
                Start-Sleep -Seconds 1
            }
        }
        Verdict "every copy reached live play" $live
        # Play on (the copies skate their CPUs and humans with no input) and stay identical.
        $playEnd = $clock.Elapsed.TotalSeconds + $(if ($live) { $PlaySeconds } else { 0 })
        # -SkipStoppages: every copy presses A every 2 s, as players skip each replay and story
        # (0.31.5 then froze ~30 s at almost every stoppage). In live play A is a pass.
        $press = 0
        $voteAt = if (($VoteKick -or $Forfeit) -and $live) { $clock.Elapsed.TotalSeconds + 15 } else { -1 }
        $voteFrom = @{}
        $shotAt = -1; $passShotAt = -1
        # -Waiting: at the 1st period's end (its story opens the waiting list) each player in turn
        # presses A until its own copy reports the resume list.
        $pauseAt = if ($Waiting -and $live) { 0 } else { -1 }
        $pauseFrom = @{}
        $liveFrom = @{ 1 = (LogSize 1); 2 = (LogSize 2); 3 = (LogSize 3) }
        if ($Waiting) { $playEnd = [Math]::Max($playEnd, $clock.Elapsed.TotalSeconds + 240) }
        $afkMove = 0; $afkOut = $false; $afkWarned = $false
        if ($Afk -and $live) { $playEnd = $clock.Elapsed.TotalSeconds + $AfkSeconds + 150; Say "Player$Afk lets go of the controller" }
        while ($clock.Elapsed.TotalSeconds -lt $playEnd -and -not (Down).Count) {
            if ($Afk -and $clock.Elapsed.TotalSeconds - $afkMove -ge 5) {
                $afkMove = $clock.Elapsed.TotalSeconds
                foreach ($n in 1..3) { if ($n -ne $Afk) { Send $n @("LX 24000 700", "LY 24000 700", "LX -24000 700", "LY -24000 700") } }
            }
            if ($Afk -and -not $afkWarned -and (LogFrom $Afk $liveFrom[$Afk]) -match "\[match-notice\] Are you still there") { $afkWarned = $true; WindowShots "afk_warned" }
            if ($Afk -and -not $afkOut -and (LogFrom $Afk $liveFrom[$Afk]) -match "\[afk\] server: out") {
                $afkOut = $true; Say "Player$Afk was taken out"; Start-Sleep -Seconds 3; WindowShots "afk_out"
                foreach ($n in 1..3) { $voteFrom[$n] = LogSize $n }
                $playEnd = $clock.Elapsed.TotalSeconds + 25
            }
            if ($shotAt -ge 0 -and $clock.Elapsed.TotalSeconds -ge $shotAt) { WindowShots "vote"; $shotAt = -1 }
            if ($passShotAt -ge 0 -and $clock.Elapsed.TotalSeconds -ge $passShotAt) { WindowShots "vote_result"; $passShotAt = -1 }
            if ($voteAt -ge 0 -and $clock.Elapsed.TotalSeconds -ge $voteAt) {
                foreach ($n in 1..3) { $voteFrom[$n] = LogSize $n }
                if ($Forfeit -eq "solo") {
                    Say "Player3 starts a forfeit vote (alone on his team)"
                    Send 3 @("say /forfeit")
                } elseif ($Forfeit -eq "pause") {
                    Say "Player1 starts a forfeit vote from the pause menu (Player2 answers yes)"
                    Send 1 @("START", "wait 3000", "shot ff_1_pause", "DOWN", "wait 700", "shot ff_2_item", "A", "wait 2000",
                             "shot ff_3_confirm", "UP", "wait 700", "shot ff_4_yes", "A", "wait 2000", "shot ff_5_after")
                } elseif ($Forfeit) {
                    Say "Player1 starts a forfeit vote (Player2 answers $Forfeit)"
                    Send 1 @("say /forfeit")
                } else {
                    Say "Player1 starts a vote to kick Player3 (Player2 answers $VoteKick)"
                    Send 1 @("say /kick Player3")
                }
                $voteAt = -1
                $late = if ($Forfeit -eq "pause") { 8 } else { 0 }   # the menu steps take ~8 s
                $shotAt = $clock.Elapsed.TotalSeconds + 4 + $late
                $passShotAt = $clock.Elapsed.TotalSeconds + 11 + $late
                $playEnd = [Math]::Max($playEnd, $clock.Elapsed.TotalSeconds + 30)
            }
            if ($pauseAt -ge 0 -and (LogFrom 1 $liveFrom[1]) -match "\[waiting\] skip: waiting for") {
                foreach ($n in 1..3) { $pauseFrom[$n] = LogSize $n }
                Say "period end: Player1, Player2, then Player3 press A through the intermission"
                Start-Sleep -Seconds 2; WindowShots "waiting_period_end"
                foreach ($n in 1..3) {
                    $until = $clock.Elapsed.TotalSeconds + 120
                    $done = if ($n -lt 3) { "\[waiting\] resume: waiting for" } else { "\[waiting\] resume: nobody left" }
                    $who = if ($n -lt 3) { $n } else { 1 }
                    while ($clock.Elapsed.TotalSeconds -lt $until -and (LogFrom $who $pauseFrom[$who]) -notmatch $done) { Send $n @("A"); Start-Sleep -Seconds 3 }
                    Say "Player$n continued$(if ((LogFrom $who $pauseFrom[$who]) -notmatch $done) { ' (no report: timed out)' })"
                    Start-Sleep -Seconds 2; WindowShots "waiting_resume_after_p$n"
                }
                $pauseAt = -1
                $playEnd = [Math]::Max($clock.Elapsed.TotalSeconds + 20, $clock.Elapsed.TotalSeconds)
            }
            if ($SkipStoppages -and $clock.Elapsed.TotalSeconds - $press -ge 2) { foreach ($n in $(if ($OnlyP1Skips) { @(1) } else { 1..3 })) { Send $n @("A") }; $press = $clock.Elapsed.TotalSeconds }
            Start-Sleep -Seconds 1
        }
        $down = Down
        Shots "04_end"
        Pause 2
        Verdict "every copy up" ($down.Count -eq 0) $(if ($down.Count) { "Player$($down -join ', Player') down" })
        if ($VoteKick) {
            $v = @{}; foreach ($n in 1..3) { $v[$n] = if ($voteFrom.Count) { LogFrom $n $voteFrom[$n] } else { "" } }
            foreach ($n in 1..3) { Verdict "Blaze knows Player${n}'s side" (Blaze "Player$n is on side [01]") }
        }
        if ($Afk) {
            Verdict "Player$Afk is warned" $afkWarned
            Verdict "Player$Afk is taken out" $afkOut
            Verdict "Blaze: Player$Afk was away, a loss" (Blaze "Player$Afk was away from the controller: a loss, out of the match")
            foreach ($n in 1..3) {
                if ($n -eq $Afk) { continue }
                $all = LogFrom $n $liveFrom[$n]
                Verdict "Player$n is told, never warned nor taken out" ($all -match "\[afk\] server: gone\tPlayer$Afk" -and $all -notmatch "Are you still there|\[afk\] server: out")
                Verdict "Player$n still plays after Player$Afk is out" ($afkOut -and (LogFrom $n $voteFrom[$n]) -match "\[probe\]")
            }
        }
        if ($Waiting) {
            foreach ($n in 1..3) {
                $all = LogFrom $n $mFrom[$n]
                $skipLines = @([regex]::Matches($all, "\[waiting\] skip: waiting for[^\r\n]*") | ForEach-Object { $_.Value })
                if ($n -eq 1) { Verdict "every waiting window shot saved" ($shotMisses.Count -eq 0) ($shotMisses -join "; ") }
                Verdict "Player${n}: waiting to skip lists Player2 and Player3 after Player1's skip" ($all -match "\[waiting\] skip: waiting for \d+=Player2 \d+=Player3 \(") (($skipLines | Select-Object -First 6) -join " | ")
                Verdict "Player${n}: every waiting name is a gamertag" ($all -notmatch "\[waiting\] [a-z]+: waiting for.*=Player \d")
                $afterPause = if ($pauseFrom.Count) { LogFrom $n $pauseFrom[$n] } else { "" }
                $order = [regex]::Matches($afterPause, "\[waiting\] resume: (waiting for[^(\r\n]*|nobody left)") | ForEach-Object { ($_.Groups[1].Value -replace " \d+=", " ").Trim() }
                $seq = ($order | Select-Object -Unique) -join " > "
                $want = @{ 1 = "waiting for Player2 Player3 > waiting for Player3 > nobody left"; 2 = "waiting for Player3 > nobody left"; 3 = "" }[$n]
                Verdict "Player${n}: waiting to resume shows '$want'" ($pauseFrom.Count -and $seq -eq $want) $seq
            }
        }
        if ($VoteKick -eq "other") {
            Verdict "Blaze refused a vote on the other team" (Blaze "refused: You can only vote out a player on your team")
            Verdict "Player1's copy was told why" ($v[1] -match "\[vote-kick\] refused: You can only vote out a player on your team")
            Verdict "no copy saw a vote" (@(1..3 | Where-Object { $v[$_] -match "started a vote to kick|\[vote-kick\] voted" }).Count -eq 0)
            Verdict "Player3 not kicked" (-not (Blaze "the other players voted them out") -and $v[3] -notmatch "voted out")
        } elseif ($VoteKick) {
            Verdict "Blaze: Player2 is the only voter" (Blaze "started a vote to kick Player3 \(2 voters\)")
            Verdict "the vote reached Player2" ($v[2] -match "\[vote-kick\] Player1 started a vote to kick Player3") ((($v[2] -split "`n") | Select-String "vote-kick") -join " | ")
            Verdict "Player2 answered $VoteKick" ($v[2] -match "\[vote-kick\] voted $VoteKick on Player3")
            Verdict "Player3 sees the vote on itself (no ballot)" ($v[3] -match "started a vote to kick Player3 \(this player\)" -and $v[3] -notmatch "\[vote-kick\] voted")
            if ($VoteKick -eq "yes") {
                Verdict "Blaze: the players voted Player3 out" (Blaze "the players voted Player3 out")
                Verdict "relay: VOTEKICK Player3's slot" (Blaze "the other players voted them out")
                Verdict "Player3's copy was told it was voted out" ($v[3] -match "\[vote-kick\] Player3 was voted out \(this player\)")
                Verdict "Player1's copy saw Player3 voted out" ($v[1] -match "\[vote-kick\] Player3 was voted out")
                Verdict "Player1 and Player2 still playing after the kick" (@(1, 2 | Where-Object { (LogFrom $_ $voteFrom[$_]) -match "\[probe\]" }).Count -eq 2)
            } else {
                Verdict "Blaze: the vote failed on a no" (Blaze "vote to kick Player3 failed: someone voted no")
                Verdict "Player1's copy saw the vote fail" ($v[1] -match "\[vote-kick\] vote to kick Player3 failed")
                Verdict "Player3 not kicked" (-not (Blaze "the other players voted them out") -and $v[3] -notmatch "voted out")
            }
        }
        if ($Forfeit) {
            $v = @{}; foreach ($n in 1..3) { $v[$n] = if ($voteFrom.Count) { LogFrom $n $voteFrom[$n] } else { "" } }
            foreach ($n in 1..3) { Verdict "Blaze knows Player${n}'s forfeit side" (Blaze "\[Forfeit\].*Player$n is on side [01]") }
            $lost = '\[forfeit\] side [01] forfeited \(this player''s side [01]: lost\)'
            $won = '\[forfeit\] side [01] forfeited \(this player''s side [01]: won\)'
            if ($Forfeit -eq "solo") {
                Verdict "Blaze: Player3 started a vote with 1 voter" (Blaze "Player3 started a forfeit vote for side [01] .*, 1 voters\)")
                Verdict "Blaze: the side forfeited" (Blaze "side [01] forfeited")
                Verdict "Player3's copy: lost" ($v[3] -match $lost)
                foreach ($n in 1..3) { Verdict "Player${n}'s match ended" ($v[$n] -match "\[chat\] match over") }
                foreach ($n in 1, 2) { Verdict "Player${n}'s copy: won" ($v[$n] -match $won) }
                foreach ($n in 1, 2) { Verdict "Player$n never saw a vote" ($v[$n] -notmatch "started a forfeit vote|\[forfeit\] voted") }
            } else {
                Verdict "Blaze: Player1 started a vote with 2 voters" (Blaze "Player1 started a forfeit vote for side [01] .*, 2 voters\)")
                Verdict "the vote reached Player2" ($v[2] -match "\[forfeit\] Player1 started a forfeit vote")
                $answer = if ($Forfeit -eq "pause") { "yes" } else { $Forfeit }
                Verdict "Player2 answered $answer" ($v[2] -match "\[forfeit\] voted $answer")
                Verdict "Player3 never saw the vote" ($v[3] -notmatch "started a forfeit vote|\[forfeit\] voted")
                if ($Forfeit -eq "pause") { Verdict "Player1 confirmed Forfeit in the pause menu" ($v[1] -match "\[spectate-ui\] forfeit") }
                if ($Forfeit -in "yes", "pause") {
                    Verdict "Blaze: the side forfeited" (Blaze "side [01] forfeited")
                    foreach ($n in 1, 2) { Verdict "Player${n}'s copy: lost" ($v[$n] -match $lost) }
                    Verdict "Player3's copy: won" ($v[3] -match $won)
                    foreach ($n in 1..3) { Verdict "Player${n}'s match ended" ($v[$n] -match "\[chat\] match over") }
                } else {
                    Verdict "Blaze: the vote failed on a no" (Blaze "forfeit vote failed: someone voted no")
                    Verdict "Player1's copy saw the vote fail" ($v[1] -match "\[forfeit\] vote failed")
                    Verdict "nobody forfeited" (-not (Blaze "side [01] forfeited"))
                    Verdict "the match went on" (@(1..3 | Where-Object { $v[$_] -match "\[chat\] match over" }).Count -eq 0)
                }
            }
        }
        Verdict "All players are done loading" $loaded
        Verdict "play started" $played
        foreach ($n in 1..3) {
            $presentation = LogFrom $n $mFrom[$n]
            # After the opening faceoff no stoppage may wait out the story barrier's 30 s fallback
            # (0.31.5 did after almost every stoppage: "fallback, busy slots 000" after a skipped story).
            # The pre-game story may: copies finish loading apart.
            $opening = $presentation.IndexOf("[story-barrier] SYNCHING: all players entered")
            $afterOpening = if ($opening -ge 0) { $presentation.Substring($opening) } else { "" }
            $fallbacks = [regex]::Matches($afterOpening, '\[story-barrier\] (\w+): local ready[^\r\n]*\(fallback')
            # The period never goes back (0.31.5/0.31.6: the first faceoff after each intermission
            # loaded the 1st period's opening checkpoint: period, score and clock back to the start).
            $order = @{ "1st" = 1; "2nd" = 2; "3rd" = 3; "OT" = 4; "SO" = 5 }
            $periods = @([regex]::Matches($presentation, '\[live-score\] [^\r\n]*\((1st|2nd|3rd|OT|SO)[ )]') | ForEach-Object { $_.Groups[1].Value })
            $back = @(for ($i = 1; $i -lt $periods.Count; $i++) { if ($order[$periods[$i]] -lt $order[$periods[$i - 1]]) { "$($periods[$i - 1]) > $($periods[$i])" } })
            Verdict "Player${n}: the period never goes back" ($back.Count -eq 0) "periods seen: $(($periods | Select-Object -Unique) -join ', ')$(if ($back.Count) { "; went back: $($back -join ', ')" })"
            # The faceoff agreement may only swap in a checkpoint of the same faceoff (take ticks
            # close); one from earlier in the match is the reset itself.
            $stale = @([regex]::Matches($presentation, 'take tick (\d+) vs (\d+)\): loading the first copy') |
                Where-Object { [Math]::Abs([double]$_.Groups[1].Value - [double]$_.Groups[2].Value) -gt 60000 } |
                ForEach-Object { "$($_.Groups[1].Value) vs $($_.Groups[2].Value)" })
            Verdict "Player${n}: no faceoff loads a checkpoint from another part of the match" ($stale.Count -eq 0) $(if ($stale.Count) { "take ticks $($stale -join ', ')" })
            # Every faceoff checkpoint must get the relay's agreement, as online (a relay without
            # NHL_DEDICATED_OBSERVER_KEY never answered: copies split at the opening puck drop).
            $unagreed = [regex]::Matches($presentation, '\[c1\] checkpoint X \d+: no agreement from the relay').Count
            $agreed = [regex]::Matches($presentation, '\[c1\] checkpoint X \d+: relay answered').Count
            Verdict "Player${n}: the relay agrees every faceoff checkpoint" ($agreed -gt 0 -and $unagreed -eq 0) "$agreed answered, $unagreed not"
            Verdict "Player${n}: no stoppage waits for the 30 s fallback" ($opening -ge 0 -and $fallbacks.Count -eq 0) `
                $(if ($opening -lt 0) { "no opening SYNCHING" } elseif ($fallbacks.Count) { "$($fallbacks.Count) fallback(s): $(($fallbacks | ForEach-Object { $_.Groups[1].Value }) -join ', ')" })
            if ($OnlyP1Skips) {
                # A skip ends only the skipper's own presentation (it publishes Busy without In).
                $skipped = $presentation -match '\[story-barrier\].*: skipped here at index'
                Verdict "Player${n}: expected skipper" ($skipped -eq ($n -eq 1))
            }
        }
        # Each copy's starting lineup (online/client/lobby/lobby_positions.cpp): everyone controls the player of
        # the position they readied at (players reported picking C and playing G). With Club Rules on the
        # game's own lobby exchange holds them there from their join-order entry, so only the player counts.
        $want = @{ "=Player1" = $(if ($P1RD) { 13 } else { 12 }); "=Player2" = 0; "=Player3" = $(if ($P3Goalie) { 18 } else { 1 }) }
        if ($P3Idle) {   # the row the countdown placed him at (a goalie: 18 or 19)
            $placed = [regex]::Match((LogFrom 1 $mFrom[1]), "\[lineup\] pick: Player3 (\w+)").Groups[1].Value
            $want["=Player3"] = @{ C = "1"; RW = "2"; LW = "0"; RD = "13"; LD = "12"; G = "1[89]" }[$placed]
            Say "Player3 placed by the countdown at '$placed'"
        }
        if ($ClubRulesOff) {   # a row's player: the team's first-line player there (Any: none, -1)
            # From Player1's "first line in the match's team data" lines: an NHL team's first line is not at
            # fixed roster numbers (C 1, RW 2, LW 0, RD 13, LD 12 hold only for EASHL club teams).
            $rowName = @("", "C", "RW", "LW", "RD", "LD", "G")
            $log1 = LogFrom 1 $mFrom[1]
            $want = @{}
            foreach ($n in 1..3) {
                $pos = $rowName[$pickRow[$n]]
                if (-not $pos) { $want["=Player$n"] = -1; continue }
                $team = [regex]::Match($log1, "\[lineup\] first faceoff team (\d):[^\r\n]*=Player$n\(").Groups[1].Value
                $line = [regex]::Match($log1, "\[lineup\] first faceoff team $team first line in the match's team data:[^\r\n]*").Value
                $want["=Player$n"] = [regex]::Match($line, " $pos (-?\d+)").Groups[1].Value
            }
        }
        # Every copy plays the same match: the same human in the same entry of each team (owner differs per copy).
        $views = @(1..3 | ForEach-Object {
            (@([regex]::Matches((LogFrom $_ $mFrom[$_]), "\[lineup\] first faceoff team \d:.*") | ForEach-Object { $_.Value -replace "\(owner [0-9A-F]+, ", "(" }) -join " | ") })
        Verdict "match $($match): every copy has the same lineup" ($views[0] -and $views[0] -eq $views[1] -and $views[0] -eq $views[2]) ($views -join " || ")
        foreach ($n in 1..3) {
            $lines = @([regex]::Matches((LogFrom $n $mFrom[$n]), "\[lineup\] first faceoff team \d:.*") | ForEach-Object { $_.Value })
            $bad = @($want.Keys | Where-Object { -not ($lines -match ([regex]::Escape($_) + "\(owner [0-9A-F]+, held to $($want[$_])\)")) })
            Verdict "match $($match): Player$n's lineup (held to: Player1 $($want['=Player1']), Player2 $($want['=Player2']), Player3 $($want['=Player3']))" ($lines.Count -ge 2 -and $bad.Count -eq 0) ($lines -join " | ")
        }
        if ($ClubRulesOff) {
            # Humans play their position on whatever line is out (online/client/match/team_play_lines.cpp FollowLines). A snapshot:
            # "team T (N): ice G s s s s s s box ...", the team's on-ice slots (the goalie, then the
            # skaters in no fixed order), each a roster index, "-" none, "*" in the box. A hold that moves:
            # "[lines] follow: team T entry E (owner X) held a -> b (...), controller C", logged in the same
            # order; the human's controller goes with the hold ("[lines] controlled: tTrR=cC ..." on a change).
            $log1 = LogFrom 1 $mFrom[1]
            $events = @([regex]::Matches($log1, "\[lines\] (?:ice: ([^\r\n]*)|follow: team (\d) entry \d \(owner [0-9A-F]+\) held (\d+) -> (\d+))"))
            $groupsSeen = @{}
            $skaters = { param($s) @($s | Select-Object -Skip 1 | Where-Object { $_ -match '^\d+$' }) }
            foreach ($n in 1..3) {
                $held = "$($want["=Player$n"])"
                if ($held -eq "-1" -or -not $held) { continue }
                $first = $held
                $team = [regex]::Match($log1, "\[lineup\] first faceoff team (\d):[^\r\n]*=Player$n\(").Groups[1].Value
                $full = 0; $run = 0; $longest = 0; $twice = 0; $moves = @(); $groups = @{}
                foreach ($e in $events) {
                    if ($e.Groups[2].Success) {
                        if ($e.Groups[2].Value -eq $team -and $e.Groups[3].Value -eq $held) { $held = $e.Groups[4].Value; $moves += $held }
                        continue
                    }
                    foreach ($t in [regex]::Matches($e.Groups[1].Value, "team (\d) \((\d+)\): ice ((?:\s*[-\d*]+)+) box")) {
                        if ($t.Groups[1].Value -ne $team) { continue }
                        $snap = @($t.Groups[3].Value.Trim() -split "\s+")
                        $ids = @($snap | Where-Object { $_ -match '^\d+$' })
                        if (@($ids | Select-Object -Unique).Count -ne $ids.Count) { $twice++ }
                        $on = & $skaters $snap
                        # Full-strength snapshots only: five skaters on, none in the box.
                        if ($on.Count -ne 5 -or ($snap -match '\*')) { continue }
                        $full++
                        $groups[(($on | Sort-Object) -join ",")] = 1
                        # A change on the fly logs a snapshot or two before the line's player at his slot is on.
                        if ($on -contains $held) { $run = 0 } else { $run++; $longest = [Math]::Max($longest, $run) }
                    }
                }
                $groupsSeen[$team] = $groups.Count
                Verdict "match $($match): Player$n (team $team, first held $first) follows his position to the line out" `
                    ($full -gt 0 -and $moves.Count -gt 0 -and $longest -le 2 -and $twice -eq 0) `
                    "$full full-strength snapshots, held to $first then $($moves -join ', '); longest run without his player $longest; someone on twice in $twice"
                if ($moves.Count) {
                    # Each player he follows to gets his controller then, not at the next faceoff: the
                    # follow line names it and the next "controlled" change has that player on it.
                    $played = @(); $missed = @()
                    foreach ($f in [regex]::Matches($log1, "\[lines\] follow: team $team entry \d \(owner [0-9A-F]+\) held \d+ -> (\d+) \([^)]*\), controller (\w+)")) {
                        $to = $f.Groups[1].Value; $c = $f.Groups[2].Value
                        if (-not ($moves -contains $to)) { continue }
                        $after = $log1.Substring($f.Index)
                        if ($c -ne "none" -and $after -match "\[lines\] controlled:[^\r\n]* t$($team)r$($to)=c$c\b") { $played += $to } else { $missed += "$to (controller $c)" }
                    }
                    Verdict "match $($match): Player$n plays each player he follows to (the controller goes with the hold)" `
                        ($played.Count -gt 0 -and $missed.Count -eq 0) "played $($played -join ', '); missed $($missed -join ', ')"
                }
            }
            # The checks above mean something only if the lines changed: some team with a human went
            # through three skater groups (its first line, a penalty unit, the next line after it).
            $most = ($groupsSeen.Values | Measure-Object -Maximum).Maximum
            Verdict "match $($match): the lines changed during play (most skater groups a team with a human had: $most)" ($most -ge 3)
            # Every copy moves the same holds at the same points (owner differs per copy).
            $follows = @(1..3 | ForEach-Object {
                (@([regex]::Matches((LogFrom $_ $mFrom[$_]), "\[lines\] follow: [^\r\n]*") | ForEach-Object { $_.Value -replace "\(owner [0-9A-F]+\) ", "" }) -join " | ") })
            Verdict "match $($match): every copy moved the same holds" ($follows[0] -and $follows[0] -eq $follows[1] -and $follows[0] -eq $follows[2]) ($follows -join " || ")
            # A follow in live play (the last "controlled" change before it has humans on: a whistle drops
            # every controller) must leave the new player controlled at the next change, before any faceoff.
            $live = 0; $liveMissed = @()
            foreach ($f in [regex]::Matches($log1, "\[lines\] follow: team (\d) entry \d \(owner [0-9A-F]+\) held \d+ -> (\d+) \([^)]*\), controller (\w+)")) {
                $before = [regex]::Matches($log1.Substring(0, $f.Index), "\[lines\] controlled:([^\r\n]*)")
                if (-not $before.Count -or $before[$before.Count - 1].Groups[1].Value.Trim() -eq "none") { continue }
                $live++
                $next = [regex]::Match($log1.Substring($f.Index), "\[lines\] controlled:([^\r\n]*)")
                if (-not ($next.Success -and $next.Groups[1].Value -match "\bt$($f.Groups[1].Value)r$($f.Groups[2].Value)=c$($f.Groups[3].Value)\b")) {
                    $liveMissed += "team $($f.Groups[1].Value) -> $($f.Groups[2].Value)"
                }
            }
            Verdict "match $($match): a human changing on the fly plays the player coming on at once, not at the next whistle" `
                ($live -gt 0 -and $liveMissed.Count -eq 0) "$live hold(s) moved in live play; not played: $($liveMissed -join ', ')"
            $warn = @([regex]::Matches($log1, "\[lines\] follow: [^\r\n]*not handed over[^\r\n]*") | ForEach-Object { $_.Value })
            Verdict "match $($match): every moved hold took its human's controller" ($warn.Count -eq 0) ($warn -join " | ")
        }
        if ($match -lt $MatchCount) { LeaveMatchAll }
    }
    $ok = $true
} catch {
    Say "stopped: $_"
} finally {
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop | Out-Null
    # -Stop only stops games under this checkout; an -Exe from elsewhere is stopped here.
    foreach ($id in $pids.Values) { Stop-Process -Id $id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 2
    if ($Lock) { Remove-Item $Lock -ErrorAction SilentlyContinue }
    foreach ($n in 1..3) {
        $d = Join-Path $ol "p$n"
        $fatal = Select-String -Path (LogOf $n) -Pattern "\[FATAL\].*" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($fatal) { Add-Content $summary "Player$n $($fatal.Matches[0].Value)" }
        Copy-Item (LogOf $n) $Out -ErrorAction SilentlyContinue
        foreach ($png in Get-ChildItem (Join-Path $d "p_*.png") -ErrorAction SilentlyContinue) {
            Move-Item $png.FullName (Join-Path $Out ("p$n" + $png.Name.Substring(1))) -Force
        }
    }
    Copy-Item $blazeLog $Out -ErrorAction SilentlyContinue
    # The copies' per-tick digests, each against Player1's, from kickoff (tools\analysis\digest_compare.py).
    $digests = @(1..3 | ForEach-Object { Get-ChildItem (Join-Path $ol "p$_") -Filter "probe_digest_*.csv" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1 })
    foreach ($n in 1..3) {
        $digest = Get-ChildItem (Join-Path $ol "p$n") -Filter "probe_digest_*.csv" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
        if ($digest) { Copy-Item -LiteralPath $digest.FullName -Destination (Join-Path $Out "probe_p$n.csv") -Force }
    }
    if ($ok -and @($digests | Where-Object { $_ }).Count -eq 3) {
        foreach ($n in 2, 3) {
            $file = Join-Path $Out "digest_p1_p$n.txt"
            # Queue removals can differ during SYNCHING. Align only when the
            # opening checkpoints identify the same faceoff and wire record.
            $pattern = '\[c1\] captured: X (\d+) \(seq (\d+)[^)]*\).* ordinal (\d+) '
            $a = Get-Content (Join-Path $Out 'nhllegacy_p1.log') | Select-String $pattern | Select-Object -First 1
            $b = Get-Content (Join-Path $Out "nhllegacy_p$n.log") | Select-String $pattern | Select-Object -First 1
            $offset = 0
            if ($a -and $b -and $a.Matches[0].Groups[2].Value -eq $b.Matches[0].Groups[2].Value -and
                $a.Matches[0].Groups[3].Value -eq $b.Matches[0].Groups[3].Value) {
                $offset = [int]$a.Matches[0].Groups[1].Value - [int]$b.Matches[0].Groups[1].Value
            }
            py (Join-Path $repo "tools\analysis\digest_compare.py") $digests[0].FullName $digests[$n - 1].FullName "--index-offset-b=$offset" | Set-Content $file
            # X is a local removal count, and its offset can change after a
            # native alignment frame. Keep that report, but judge actual live
            # state by the restored native game tick, requiring useful coverage.
            $liveFile = Join-Path $Out "digest_live_p1_p$n.txt"
            py (Join-Path $repo "tools\analysis\digest_compare.py") $digests[0].FullName $digests[$n - 1].FullName --live-game-time | Set-Content $liveFile
            $liveText = Get-Content $liveFile
            $coverage = $liveText | Select-String 'common ticks: (\d+)' | Select-Object -First 1
            $liveSame = $coverage -and [int]$coverage.Matches[0].Groups[1].Value -ge 30 -and
                [bool]($liveText -match 'identical on every common tick')
            Verdict "Player1 and Player$n identical at live game times ($(Split-Path $liveFile -Leaf))" $liveSame
        }
    } elseif ($ok) { Verdict "every copy wrote probe digests" $false }
    Verdict "run completed" $ok
    $pass = @($verdicts | Where-Object { $_ -like "FAIL*" }).Count -eq 0
    Add-Content -Path $summary -Value (@("", "result: $(if ($pass) { 'PASS' } else { 'FAIL' }) in $([int]$clock.Elapsed.TotalSeconds) s") + $verdicts)
    Write-Host "[three-humans] result: $(if ($pass) { 'PASS' } else { 'FAIL' }) ($summary)"
}
if (-not $ok -or -not $pass) { exit 1 }
