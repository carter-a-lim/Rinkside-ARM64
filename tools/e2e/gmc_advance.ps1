# GM Connected in the real game: two copies make a league, change lines, trade, advance it, crash in the middle of an
# advance, go on, and play their head-to-head game. Every step is judged by what the league service stored (tools\e2e\gmc_league.py), not by the
# picture, so a lost button press or a screen that only looks right cannot pass.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\gmc_advance.ps1 -Out <dir> -Exe <path> -GameRoot <dir> -GmcTemplate <file>
#   -Exe <path>          game program (default: the dev build)
#   -GameRoot <dir>      game files (default: game\ beside the exe); its _mods from this checkout's ui_patch.py
#   -GmcTemplate <file>  32-team league template (tools\content\gmc_template32.py; default out\gmc-template.json.gz)
#   -Advances <n>        advances after the crash (default 3; about 40 play a whole season, its playoffs and the summer)
#   -Period <3|4|5>      only longer schedule periods: Player1 makes the league with 4 weeks (3), half a season (4) or to
#                        the season's end (5) picked in the menu and advances it -Advances times, alone
#   -FromDb <file>       with -Period: go on with this league (gmconnected.db, or one of the last three before-<advance>.db, of
#                        an earlier -Out) in place of a new one
#   -Python              the Python league service in place of the Rust one
#   -Play <s>            seconds of the head-to-head game (default 45)
#   -Watch               only the league and its head-to-head game, which a third player who is in no league spectates: they
#                        must have the GMs' two teams, stay in step and get out when the game ends
#   -Budget <s>          abort after this many seconds (default 1200)
# Writes to <Out>: summary.txt and result.json (rig\Rig.psm1), league-<step>.json (every roster and line at that step),
# shots\*.png, gmconnected.db (the league as the run left it, to replay a failure from) and the logs.
#
# Ways this can fail, written down before the script (AGENTS.md), and what notices each:
#   1  the game crashes, hangs or its log goes silent in any step: the watchdogs of Rig.psm1
#   2  a press is lost in a menu transition: each step waits for the screen's own event, and the steps that change the
#      league are tried again until the service has the change, then fail
#   3  another program answers on port 80, so the game plays on another server: the port's owner is checked first
#   4  an earlier run's league is still in the database: it is moved to <Out> before the start
#   5  the league has 30 teams or the wrong team was picked: members and team count are read back
#   6  the second GM cannot find, join or open the league, or their team never loads in Team Select
#   7  a trade is lost, carried out twice, or leaves a player on both teams or none
#   8  a line change is not stored, or an advance puts the old line back
#   9  the commissioner's game dies in the middle of an advance and the league stays half played: the digest of every
#      record must be the one from before the advance
#  10  an advance never ends, fails and is taken back, or ends without moving the day
#  11  rosters drift apart as the league plays (a player on two teams, a line slot with a player who left): "problems"
#      must be empty after every step
#  12  the service logs an error the game hides
#  13  the two GMs' game never starts, or is played with different teams: "[match-teams]" of both logs, after a line of
#      each team was changed between the two copies' readings; a desync: the sync checks of $Play s of play
#  14  the GM who stays is stuck after the other one leaves the game
#  15  -Period: the menu does not offer the length or the league stores another one; a period has another length than
#      picked, stops in the middle of the season or runs past its end; games in it get no result
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Exe = "out\build\win-amd64-vk-ffx\nhllegacy.exe",
    [string]$GameRoot = "",
    [string]$GmcTemplate = "out\gmc-template.json.gz",
    [int]$Advances = 3,
    [ValidateSet(0, 3, 4, 5)][int]$Period = 0,
    [string]$FromDb = "",
    [switch]$Python,
    [int]$Play = 45,
    [switch]$Watch,
    [int]$Budget = 1200
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $repo
Import-Module (Join-Path $PSScriptRoot "rig\Rig.psm1") -Force -DisableNameChecking
. (Join-Path $PSScriptRoot "logscan.ps1")
function Absolute([string]$p) { if ([IO.Path]::IsPathRooted($p)) { [IO.Path]::GetFullPath($p) } else { [IO.Path]::GetFullPath((Join-Path $repo $p)) } }
$Out = Absolute $Out; $Exe = Absolute $Exe; $GmcTemplate = Absolute $GmcTemplate
if (-not $GameRoot) { $GameRoot = Join-Path (Split-Path $Exe) "game" }
$GameRoot = Absolute $GameRoot
$run = Join-Path $repo "out\online-test"
$copies = Join-Path $repo "out\online-local"
$from = if ($FromDb) { Absolute $FromDb } else { "" }
$db = Join-Path $run "gmconnected.db"
$serverLog = Join-Path $run "matchserver.log"
$api = "http://127.0.0.1:8470/api"
$league = Join-Path $PSScriptRoot "gmc_league.py"
$commissioner = 23   # Pittsburgh
$gm = 30             # Seattle: a team the 30-team game does not know

function LogOf([int]$n) { Join-Path $copies "p$n\nhllegacy_p$n.log" }
function PadOf([int]$n) { Join-Path $copies "p$n\pad.txt" }
# "DOWN*7;A;wait 2500": presses with 350 ms between them (a press during a menu transition is dropped).
function Keys([int]$n, [string]$keys) {
    $lines = foreach ($k in $keys -split ";") {
        $name, $times = $k.Trim() -split "\*"
        for ($i = 0; $i -lt $(if ($times) { [int]$times } else { 1 }); $i++) { $name; if ($name -notlike "wait*" -and $name -notlike "shot*") { "wait 350" } }
    }
    Send-Pad (PadOf $n) @($lines)
}
function Shot([int]$n, [string]$name) { Send-Pad (PadOf $n) @("shot $name") }
function State { (& py $league state $db) | ConvertFrom-Json }
function Check([string]$step, [switch]$MidAdvance) {
    $c = (& py $league check $db (Join-Path $Out "league-$step.json")) | ConvertFrom-Json
    if ($MidAdvance) { return $c }  # records of one team may be in and the other's not yet
    Verdict "rosters whole: $step" (-not $c.problems.Count) (@($c.problems | Select-Object -First 5) -join "; ")
    if ($c.unlisted.Count) { Say "$step`: $($c.unlisted.Count) players whose record names a team that does not list them: $(@($c.unlisted | Select-Object -First 8) -join ', ')" }
    $c
}
# What the copy's log holds after byte $from (0 again once the log was rotated).
function ReadFrom([string]$file, [long]$from) {
    $f = [IO.File]::Open($file, "Open", "Read", "ReadWrite, Delete")
    try { $null = $f.Seek($from, "Begin"); (New-Object IO.StreamReader $f).ReadToEnd() } finally { $f.Dispose() }
}
# A log of 5 MB is renamed to .1.log and begun anew: what came since $from is then in both.
function LogFrom([int]$n, [long]$from) {
    try {
        $log = LogOf $n
        if ((Get-Item $log).Length -ge $from) { return ReadFrom $log $from }
        "$(ReadFrom ($log -replace '\.log$', '.1.log') $from)$(ReadFrom $log 0)"
    } catch { "" }
}
function LogSize([int]$n) { try { (Get-Item (LogOf $n)).Length } catch { 0 } }
# Presses, then waits for the log to show $until; tried again when nothing came (a lost press), at most $tries times.
function Go([string]$what, [int]$n, [string]$keys, [string]$until, [int]$max = 20, [int]$tries = 1) {
    for ($try = 1; ; $try++) {
        $from = LogSize $n
        Keys $n $keys
        $end = (Get-RigSeconds) + $max
        while ((Get-RigSeconds) -lt $end) { Assert-RigHealthy; if ((LogFrom $n $from) -match $until) { Say $what; return }; Start-Sleep -Milliseconds 300 }
        if ($try -ge $tries) { Shot $n "stuck"; Pause-Rig 2; throw "no $what after $try tries of $max s" }
    }
}
# The game asks the league service in long runs of requests and drops presses meanwhile: waits for $still s without a run.
# The hub asks for the mail once a second or so for minutes: that is no run.
function Quiet([int]$n, [double]$still = 2, [int]$max = 60) {
    $size = LogSize $n; $all = [Diagnostics.Stopwatch]::StartNew(); $asked = @()
    while ($true) {
        if ($all.Elapsed.TotalSeconds -gt $max) { throw "Player$n still loads after $max s" }
        Assert-RigHealthy
        Start-Sleep -Milliseconds 250
        $now = $all.Elapsed.TotalSeconds
        $asked = @($asked | Where-Object { $_ -gt $now - $still }) + @([regex]::Matches((LogFrom $n $size), "league request") | ForEach-Object { $now })
        $size = LogSize $n
        if ($now -ge $still -and $asked.Count -le [math]::Ceiling($still * 1.3)) { return }
    }
}
# Until the service holds what $cond asks of State.
function Stored([string]$what, [int]$max, [scriptblock]$cond) {
    $end = (Get-RigSeconds) + $max
    while ((Get-RigSeconds) -lt $end) { Assert-RigHealthy; $s = State; if (& $cond $s) { Say $what; return $true }; Start-Sleep -Milliseconds 400 }
    $false
}

# A copy signed in and in the main menu.
function Start-Copy([int]$n) {
    Remove-Item (LogOf $n) -ErrorAction SilentlyContinue
    $token = (Invoke-RestMethod "$api/login" -Method Post -ContentType "application/json" -Body (@{ username = "Player$n"; password = "online-test" } | ConvertTo-Json)).token
    $ticket = (Invoke-RestMethod "$api/game-ticket" -Method Post -Headers @{ Authorization = "Bearer $token" } -ContentType "application/json" -Body "{}").ticket
    $before = "x," * ($n - 1)
    & (Join-Path $PSScriptRoot "online_local.ps1") -GameRoot $GameRoot -Exe $exeArg -Count ([math]::Max(2, $n)) -Only $n -DevPad -Tunnel 127.0.0.1:47801 `
        -Accounts "$before$token" -Tickets "$before$ticket" | Out-Null
    Watch $n
}
function Process-Of([int]$n) {
    $p = @(Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.ExecutablePath -eq $Exe -and $_.CommandLine -match "online-local\\p$n\\" })
    if ($p.Count -ne 1) { throw "$($p.Count) processes of Player$n" }
    [int]$p[0].ProcessId
}
function Watch([int]$n) { Add-RigCopy -Name "Player$n" -Log (LogOf $n) -Process (Process-Of $n) -QuietSec 60 }
# As versus_afk_queue.ps1: A at the language picker, START at the title, A on the first-run screens.
function Wait-MainMenu([int]$n) {
    $script:next = 0
    Until "Player$n in the main menu" 180 {
        $log = LogOf $n
        if (LogMatch $log "WelcomeBackScreen::_OnContinue") { return $true }
        if ((Get-RigSeconds) -ge $script:next) {
            $script:next = (Get-RigSeconds) + 3
            $draws = Get-RigDraws $log
            if (-not (LogMatch $log "\[db-open\] db\\nhlng\.db")) { Keys $n "A" }
            elseif (LogMatch $log "selectexperience\.big") { Keys $n "A" }
            elseif ($draws -ge 55 -and $draws -lt 85) { Keys $n "START" }
        }
        $false
    }
    Pause-Rig 4
}
function Open-Menu([int]$n) { Go "Player$n in GM Connected" $n "DOWN*7;A" "AddMenuLabel\(newLabelText = GM CONNECTED" 15; Pause-Rig 1.5 }
# From GM Connected's own menu, $keys to "My leagues".
function Enter-League([int]$n, [string]$keys) {
    Go "Player$n's leagues" $n $keys "changeMainScreen\(\).*MudMyDynasties" 25
    $script:place[$n] = "Mailbox"
    Quiet $n 1.5
    Go "Player$n in the league" $n "A" "changeMainScreen\(\).*MudHubScreen" 30 2
    Quiet $n 2.5
}
function Open-Hub([int]$n) { Open-Menu $n; Enter-League $n "A" }
# The hub's menu, the cursor on $entry. It opens where it was left (the mailbox at first) and wraps around at both ends.
# "Schedule" and what follows move down one once the season has games.
$script:place = @{ 1 = "Mailbox"; 2 = "Mailbox" }
$menu = "Mailbox", "Members", "GmOptions", "Trade", "Coaching", "Stats", "Schedule", "Advance"
function Hub-Menu([int]$n, [string]$entry, [bool]$season = $true) {
    $list = @($menu | Where-Object { $season -or $_ -ne "Schedule" })
    $steps = [array]::IndexOf($list, $entry) - [array]::IndexOf($list, $script:place[$n])
    $script:place[$n] = $entry
    $move = if ($steps -gt 0) { "DOWN*$steps;" } elseif ($steps -lt 0) { "UP*$(-$steps);" }
    Keys $n "START;wait 2300;${move}wait 300"; Pause-Rig (3.2 + 0.47 * [math]::Abs($steps))
}

# One advance, from the hub. $kill: the game dies that many seconds after the service noted the start.
function Advance([string]$step, [double]$kill = 0, [bool]$season = $true, [int]$max = 180) {
    $from = State
    for ($try = 1; ; $try++) {
        Hub-Menu 1 "Advance" $season
        # "All unplayed games will be simmed", the mark on Cancel.
        $size = LogSize 1
        Keys 1 "A"
        for ($i = 0; $i -lt 20 -and (LogFrom 1 $size) -notmatch "advancing the tick"; $i++) { Pause-Rig 0.5 }
        if ($i -eq 20) { Shot 1 "stuck"; Pause-Rig 2; throw "${step}: the hub's menu was on another entry" }
        Keys 1 "wait 800;UP;wait 400;A"
        if (Stored "$step started on day $($from.day)" 15 { param($s) $s.advancing }) { break }
        if ($try -ge 3) { Shot 1 "stuck"; Pause-Rig 2; throw "$step never started" }
        Keys 1 "B;wait 1500;B"; Quiet 1
    }
    if ($kill) {
        Pause-Rig $kill
        Remove-RigCopy "Player1"
        Stop-Process -Id (Process-Of 1) -Force
        Say "Player1's game ended $kill s into $step"
        return
    }
    $at = Get-RigSeconds
    if (-not (Stored "$step ended" $max { param($s) -not $s.advancing })) { throw "$step still runs after $max s" }
    $to = State
    Verdict "$step moved the day" ($to.day -gt $from.day) "$($from.day) to $($to.day) in $((Get-RigSeconds) - $at) s"
    Quiet 1 3
}

function Lines([int]$team) { (((& py $league check $db (Join-Path $Out "league-now.json")) | ConvertFrom-Json).teams."$team").lines }
# From the hub: the first line's left wing changes places with the player seven below in the list.
function Change-Line {
    $before = Lines $commissioner
    for ($try = 1; $try -le 3; $try++) {
        Hub-Menu 1 "Coaching"
        Keys 1 "A;wait 1500;A;wait 4500"; Pause-Rig 7; Quiet 1 1
        Keys 1 "A;wait 1200;DOWN*7;A;wait 1500;shot lines;B;wait 2500"; Pause-Rig 9
        for ($i = 0; $i -lt 20; $i++) {
            $now = Lines $commissioner
            $slots = @($before.PSObject.Properties.Name | Where-Object { $now.$_ -ne $before.$_ })
            if ($slots.Count) {
                Say "lines changed: $(($slots | ForEach-Object { "$_ $($before.$_) -> $($now.$_)" }) -join ', ')"
                $script:kept = @{}; foreach ($s in $slots) { $script:kept[$s] = $now.$s }
                Keys 1 "B;wait 1500;B;wait 1500"; Pause-Rig 4; Quiet 1
                return $true
            }
            Assert-RigHealthy; Start-Sleep -Milliseconds 500
        }
        Shot 1 "lines-$try"; Keys 1 "B;wait 1500;B;wait 1500;B;wait 1500"; Quiet 1
    }
    $false
}
# The changed slots still hold their players, unless one is hurt or gone (an advance then fills the slot).
function Lines-Held([string]$step, $c) {
    $team = $c.teams."$commissioner"
    $lost = @($script:kept.Keys | Where-Object { $team.lines.$_ -ne $script:kept[$_] })
    $excused = @($script:kept.Values | Where-Object { $c.injured -contains $_ -or $team.players -notcontains $_ })
    Verdict "line change kept: $step" (-not $lost.Count -or $excused.Count) "changed back: $($lost -join ', '); hurt or gone: $($excused -join ', ')"
}
# Player2 offers a trade of one player each, Player1 accepts it. The players move with the next advance.
function Trade {
    Hub-Menu 2 "Trade"
    Keys 2 "A;wait 1500;A;wait 5500"; Pause-Rig 8; Quiet 2
    Keys 2 "A;wait 2500;DOWN*8;A;wait 1500;RIGHT;LT*10;wait 2500"; Pause-Rig 17; Quiet 2
    # Not the seventh: Change-Line put that one on the first line.
    Keys 2 "A;wait 2500;DOWN*9;A;wait 2000;shot trade;Y;wait 2500"; Pause-Rig 13
    if (-not (Stored "trade offered" 20 { param($s) @($s.mail | Where-Object { $_.type -eq "trade_request" }).Count })) { Shot 2 "stuck"; throw "no trade offer" }
    $offer = @((State).mail | Where-Object { $_.type -eq "trade_request" })[0].data | ConvertFrom-Json
    $script:gives = @{}; foreach ($o in $offer) { $script:gives[[int]$o.teamid] = [int]$o.playerid }
    Keys 2 "A;wait 1500;B;wait 3000"
    Keys 1 "B;wait 4000"; Pause-Rig 5; Quiet 1
    Go "Player1's mailbox (trade)" 1 "X" "changeMainScreen\(\).*MudMailbox" 15 3
    Quiet 1 1
    Keys 1 "A;wait 2000;shot offer;UP*4;A"; Pause-Rig 5
    Verdict "trade accepted" (Stored "trade accepted" 20 { param($s) @($s.mail | Where-Object { $_.type -eq "trade_gm_accept" }).Count -eq 1 }) (
        "$commissioner gives $($script:gives[$commissioner]) for $($script:gives[$gm])")
    Keys 1 "B;wait 1500"; Pause-Rig 2; Quiet 1
}
# After the next whole advance: each player on the other team, and nowhere else.
function Trade-Done($c) {
    $wrong = foreach ($pair in @($commissioner, $gm), @($gm, $commissioner)) {
        $player = $script:gives[$pair[0]]
        $teams = @($c.teams.PSObject.Properties | Where-Object { $_.Value.players -contains $player } | ForEach-Object Name)
        # 32 and up are the farm teams: the new team may send the player down.
        if ($teams.Count -ne 1 -or ([int]$teams[0] -ne $pair[1] -and [int]$teams[0] -lt 32)) { "$player is on $($teams -join ', ')" }
    }
    Verdict "the trade moved each player once" (-not $wrong) ($wrong -join "; ")
}
# The two GMs' own game. Player1 opens the lobby and reads both teams; then a line of each changes on the service, and
# Player2, who joins after that, reads other teams than Player1 did.
function Play-HeadToHead {
    $game = (& py $league meet $db $commissioner $gm) | ConvertFrom-Json
    Say "game $($game.game) of $($game.date) is Pittsburgh against Seattle"
    Go "Player1 in the league" 1 "A" "changeMainScreen\(\).*MudHubScreen" 30 2
    Quiet 1 2.5
    Go "the question who plays" 1 "$("RY -32000 150;wait 900;" * $game.row."$commissioner")A" "\[stdPopup\] showByObj" 25
    Pause-Rig 3
    # Again when the question missed the press (a busy PC).
    Go "Player1's lobby" 1 "A" "changeMainScreen\(\).*NHLTeamSelectScreen" 12 3
    Pause-Rig 6
    & py $league relines $db $commissioner $gm | ForEach-Object { Say $_ }
    $now = Lines $commissioner
    foreach ($s in @($script:kept.Keys)) { $script:kept[$s] = $now.$s }
    Keys 2 "accept;wait 3500;A"; Pause-Rig 14
    # Select Teams, Select Jerseys, Starting Lineups, then the intros. A press while the other's is under way is dropped.
    $script:turn = 0; $script:next = 0
    Until "both in the match" 150 {
        if ((LogMatch (LogOf 1) "\[match-teams\]") -and (LogMatch (LogOf 2) "\[match-teams\]")) { return $true }
        if ((Get-RigSeconds) -ge $script:next) { $n = 1 + $script:turn++ % 2; Keys $n "A"; $script:next = (Get-RigSeconds) + 3 }
        $false
    }
    $teams = foreach ($n in 1, 2) { [regex]::Match((LogMatch (LogOf $n) "\[match-teams\].*"), "team data [0-9a-f ]+").Value.Trim() }
    Verdict "both play with the same two teams" ($teams[0] -and $teams[0] -eq $teams[1]) ($teams -join " | ")
    if ($Watch) {
        $blaze = Join-Path $run "blaze\blaze.log"
        $id = [regex]::Match((LogMatch $blaze "game \d+: play started" -Last), "game (\d+)").Groups[1].Value
        $token = (Invoke-RestMethod "$api/login" -Method Post -ContentType "application/json" -Body (@{ username = "Player3"; password = "online-test" } | ConvertTo-Json)).token
        $answer = Invoke-RestMethod "$api/spectate" -Method Post -Headers @{ Authorization = "Bearer $token" } -ContentType "application/json" -Body (@{ gameId = $id } | ConvertTo-Json)
        Say "Player3 pressed Spectate on game $id ($($answer.status))"
    }
    for ($t = 0; $t -lt $Play; $t += 5) {
        Keys 1 "RY -32000 150;LY 32000 2500;RY 32000 150"; Keys 2 "LX -32000 1500;LY 32000 1500;A"; Pause-Rig 5
    }
    $checked = [regex]::Match((LogMatch (LogOf 1) "\[sync-check\] \d+ records compared, 0 differed.*" -Last), "\d+ records compared, \d+ differed").Value
    Verdict "the copies stay in step" $checked $checked
    Shot 1 "match"; Shot 2 "match"
    if ($Watch) {
        foreach ($i in 1..4) { Shot 3 "match$i"; Pause-Rig 6 }
        $theirs = [regex]::Match((LogMatch (LogOf 3) "\[match-teams\].*"), "team data [0-9a-f ]+").Value.Trim()
        Verdict "the spectator has the GMs' two teams" ($theirs -and $theirs -eq $teams[0]) $theirs
        Verdict "the spectator caught up with play" (LogMatch (LogOf 3) "\[observer\] caught up")
        $own = LogMatch (LogOf 3) "\[observer\] self-check: \d+ records compared, 0 differed" -Last
        Verdict "the spectator is in step" ($own -and -not (LogMatch (LogOf 3) "\[observer\] sync mismatch")) "$own$(LogMatch (LogOf 3) '\[observer\] sync mismatch.*')"
    }
    # Player2 leaves from the pause menu; Player1 must get out, too.
    # In live play START opens a smaller menu, without Quit: play on until a whistle.
    for ($try = 1; ; $try++) {
        $from = LogSize 2
        Keys 2 "START"; Pause-Rig 3
        if ((LogFrom 2 $from) -match "screens/pause/PauseMenuScreen") { break }
        if ($try -ge 20) { throw "no full pause menu in $try tries" }
        Keys 2 "B;LX -32000 1500;LY 32000 1500;A"; Keys 1 "RY -32000 150;LY 32000 2500;RY 32000 150"; Pause-Rig 5
    }
    Keys 2 "UP;A;wait 2500;shot quit;UP;A"
    Pause-Rig 15
    Keys 1 "A;wait 2500;shot alone;UP;A;wait 2500;shot leave;UP;A"
    Pause-Rig 12
    Shot 1 "left"
    if ($Watch) { Pause-Rig 10; Shot 3 "left"; Pause-Rig 2; Verdict "the spectator is told that the match ended" (LogMatch (LogOf 3) "-> RS_WATCH_ENDED"); Verdict "the spectator is out of the ended game" (LogMatch (LogOf 3) "\[observer\] off") }
}

# The league's schedule period length: the second row under the name and the description, on 2 weeks.
function Pick-Period { Keys 1 "DOWN*3;wait 500;RIGHT*$($Period - 2);wait 700;shot period;wait 500" ; Pause-Rig 5 }
# Advances with a long period: how long each one was, and that no game was left out.
function Long-Periods {
    Remove-RigCopy "Player2"; Stop-Process -Id (Process-Of 2) -Force
    Verdict "the league has the length picked" ((State).period.length -eq $Period) "gametimeticklength $((State).period.length)"
    $first = (State).period; $longest = $first.end - $first.start + 1
    for ($i = $(if ($from) { 1 } else { 0 }); $i -le $Advances; $i++) {
        $p = (State).period
        & py $league save $db (Join-Path $Out "before-$i.db")
        Get-ChildItem $Out -Filter "before-*.db" | Sort-Object LastWriteTime -Descending | Select-Object -Skip 3 | Remove-Item
        Advance "advance $i" -season ($i -gt 0) -max 1500
        $c = Check "advance-$i"
        $now = $c.period
        $longest = [math]::Max($longest, $now.end - $now.start + 1)
        Say "advance ${i}: days $($p.start) to $($p.end), $($now.results - $p.results) games; the next period is $($now.start) to $($now.end) ($($now.end - $now.start + 1) days)"
        Shot 1 "hub-$i"
    }
    # A simulated game with an empty side writes past its tables; the crash comes later, somewhere else.
    $empty = Get-ChildItem (Join-Path $copies "p1\nhllegacy_p1*.log") | Select-String -Pattern "has nobody on the ice" -List | Select-Object -First 1
    Verdict "no simulated game had an empty side" (-not $empty) "$($empty.Line)"
    $want = @{ 3 = 28; 4 = 92; 5 = 150 }[$Period]
    Verdict "a period had the length picked" $(if ($Period -eq 5) { $longest -ge $want } else { $longest -eq $want }) "the longest was $longest days"
}

$env:NHL_TEST_LIGHT = "1"; $env:NHL_FAST_BOOT = "4"; $env:NHL_APT_TRACE = "1"; $env:NHL_LOG_ASSET_OPENS = "1"
$env:RINKSIDE_SERVERS = if ($Python) { "" } else { "rust" }
# Player2 leaves by the full pause menu, which opens only while play is stopped (run gw6: no whistle for 160 s).
if ($Watch) { $env:NHL_TEST_WHISTLE = "45" }
$setup = $true
$code = 1
Start-Rig -Name gmc-advance -Out $Out -Exe $Exe -Budget $Budget -OnStuck { Shot 1 "stuck"; Shot 2 "stuck"; Start-Sleep 2 }
try {
    foreach ($f in $Exe, $GameRoot, $GmcTemplate) { if (-not (Test-Path $f)) { throw "not found: $f" } }
    if (-not $Exe.StartsWith("$repo\", [StringComparison]::OrdinalIgnoreCase)) { throw "the exe must be under $repo (online_local.ps1)" }
    $exeArg = $Exe.Substring($repo.Length + 1)
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop | Out-Null
    Start-Sleep 1
    if (Get-NetTCPConnection -State Listen -LocalPort 80 -ErrorAction SilentlyContinue) { throw "port 80 is taken: the game would ask another league service" }
    foreach ($f in Get-ChildItem $run -Filter "gmconnected.db*" -ErrorAction SilentlyContinue) { Move-Item $f.FullName (Join-Path $Out "earlier-$($f.Name)") -Force }
    foreach ($n in 1, 2) { Remove-Item (Join-Path $copies "p$n\nhllegacy_p$n*.log"), (Join-Path $copies "p$n\*.png") -ErrorAction SilentlyContinue }
    if ($from) { foreach ($f in Get-ChildItem "$from*") { Copy-Item $f.FullName (Join-Path $run ($f.Name -replace [regex]::Escape((Split-Path $from -Leaf)), "gmconnected.db")) } }
    & (Join-Path $PSScriptRoot "online_test.ps1") -Tunnel -Exe $exeArg -GameRoot $GameRoot -GmcTemplate $GmcTemplate -BlazeApi:$Watch -Otp:$Watch -VersusRelay:$Watch | Out-Null
    $owner = Get-Process -Id (Get-NetTCPConnection -State Listen -LocalPort 80)[0].OwningProcess
    if (-not $Python) { Set-RigInfo "server_sha256_16" (Get-FileHash $owner.Path).Hash.Substring(0, 16).ToLower() }
    Say "servers and two copies started (league service: $($owner.ProcessName))"
    Add-RigLog -Name "match server" -Path $serverLog -Patterns @("Traceback", "panicked at", " ERROR ")
    Watch 1; Watch 2
    Wait-MainMenu 1; Wait-MainMenu 2
    $setup = $false

    if ($from) {
        Open-Menu 1
        Go "Player1's leagues" 1 "A" "changeMainScreen\(\).*MudMyDynasties" 25
        Quiet 1 1.5
        Go "Player1 in the league" 1 "A" "changeMainScreen\(\).*MudHubScreen" 30 2
        Quiet 1 2.5
        # From the trade deadline (2 March) to the draft (23 June) the hub has no "Trade".
        $day = ((State).day - 42429) % 365
        if ($day -gt 0 -and $day -le 113) { $script:menu = @($menu | Where-Object { $_ -ne "Trade" }) }
    } else {
    # The league: Player1 runs Pittsburgh. Team Select opens on Anaheim: alphabetical order, but Seattle and Vegas after Washington.
    Open-Menu 1
    Keys 1 "DOWN*2;A;wait 6000;Y;wait 1500;A;RIGHT;A;RIGHT;A;START;wait 1500"
    if ($Period) { Pause-Rig 12; Pick-Period }
    Go "team select (new league)" 1 "A" "changeMainScreen\(\).*MudSelectTeamScreen" 40
    Quiet 1
    Keys 1 "LT*10;wait 2500"; Pause-Rig 7; Quiet 1
    Keys 1 "A"
    if (-not (Stored "league created" 40 { param($s) $s.members.Count -eq 1 })) { throw "no league" }
    Verdict "commissioner's team" ((State).members[0].team -eq $commissioner) "team $((State).members[0].team)"
    # "Would you like to invite friends to your new league?" over the hub, which asks for the mail all the while.
    Until "Player1 in the league" 60 { LogMatch (LogOf 1) "changeMainScreen\(\).*MudHubScreen" }
    Pause-Rig 5; Shot 1 "created"
    Keys 1 "DOWN;A"; Pause-Rig 3
    $new = Check "new"
    Verdict "32 teams and their farm teams" (@((Get-Content (Join-Path $Out "league-new.json") -Raw | ConvertFrom-Json).teams.PSObject.Properties).Count -eq 64)
    }

    if ($Period) { Long-Periods } else {
    # Player2 finds it, asks for Seattle; Player1 lets them in.
    Open-Menu 2
    Keys 2 "DOWN;A;wait 8000;DOWN;wait 700;DOWN"; Pause-Rig 5
    Go "leagues found" 2 "A" "changeMainScreen\(\).*MudSearchResultsScreen" 25
    Quiet 2 1.5
    Keys 2 "A;wait 1500"
    Go "team select (joining)" 2 "A" "changeMainScreen\(\).*MudSelectTeamScreen" 40
    Quiet 2
    Go "Seattle loaded" 2 "LT*3" "team select: loading team" 25; Quiet 2
    Keys 2 "A;wait 1800;A;wait 3500"
    if (-not (Stored "Player2 asked to join" 25 { param($s) @($s.mail | Where-Object { $_.type -match "join|member" }).Count })) { throw "no join request" }
    Shot 2 "asked"; Keys 2 "A;wait 1500"
    Keys 1 "B;wait 4000"; Quiet 1
    Go "Player1's mailbox" 1 "X" "changeMainScreen\(\).*MudMailbox" 15 3
    Quiet 1 1
    Keys 1 "A;wait 1500;DOWN;A"
    if (-not (Stored "Player2 is in" 25 { param($s) $s.members.Count -eq 2 })) { throw "the join request was not accepted" }
    $team = @((State).members | Where-Object { $_.role -ne "commish" })[0].team
    if ($team -ne $gm) { throw "Player2 took team $team, not $gm" }
    Keys 1 "wait 1500;B;wait 1500;B"; Quiet 1

    Advance "first advance" -season $false
    # "Search leagues" is marked since the request to join.
    Enter-League 2 "UP;A"
    $null = Check "first-advance"

    if ($Watch) {
        Invoke-RestMethod "$api/register" -Method Post -ContentType "application/json" -Body (@{ username = "Player3"; password = "online-test" } | ConvertTo-Json) | Out-Null
        # A fresh game is the shortest way back to "My leagues", where Play-HeadToHead starts.
        Remove-RigCopy "Player1"; Stop-Process -Id (Process-Of 1) -Force; Start-Sleep 1
        Start-Copy 1; Wait-MainMenu 1; Start-Copy 3; Wait-MainMenu 3
        Open-Menu 1
        Go "Player1's leagues" 1 "A" "changeMainScreen\(\).*MudMyDynasties" 25
        Quiet 1 1.5
        $script:kept = @{}
        Play-HeadToHead
        throw "watched"
    }
    Verdict "line change stored" (Change-Line)
    Trade

    # The commissioner's game dies in the middle; the league must come back as it was.
    $before = Check "before-crash"
    Advance "the advance that crashes" 4
    $half = Check "half" -MidAdvance
    Verdict "the crash came in the middle" ($half.advancing -and $half.digest -ne $before.digest)
    Start-Copy 1
    Wait-MainMenu 1
    Open-Menu 1
    Go "Player1's leagues after the crash" 1 "A" "changeMainScreen\(\).*MudMyDynasties" 25
    Verdict "the league is back as before the crash" ((Stored "advance undone" 20 { param($s) -not $s.advancing }) -and (Check "restored").digest -eq $before.digest)
    Quiet 1 1.5
    Play-HeadToHead
    Open-Hub 1

    for ($i = 1; $i -le $Advances; $i++) {
        Advance "advance $i"
        $c = Check "advance-$i"
        if ($i -eq 1) { Trade-Done $c }
        Lines-Held "advance $i" $c
    }
    }
    $log = @(Get-Content $serverLog)
    Verdict "the league service logged no error" (-not @($log -match "Traceback|panicked| ERROR ").Count)
    if ($Period) { Verdict "no advance was undone" (-not @($log -match "advance undone").Count) }
    else { Verdict "one advance was undone, the crashed one" (@($log -match "advance undone").Count -eq 1) }
} catch { if ($_.Exception.Message -ne "watched") { $failure = $_.Exception.Message; Shot 1 "end"; Shot 2 "end"; Start-Sleep 2 } }
$all = @(1, 2) + $(if ($Watch) { 3 })
foreach ($n in $all) { Remove-RigCopy "Player$n" }
New-Item -ItemType Directory -Force (Join-Path $Out "shots") | Out-Null
foreach ($n in $all) {
    foreach ($f in Get-ChildItem (Join-Path $copies "p$n") -Filter *.png -ErrorAction SilentlyContinue) { Copy-Item $f.FullName (Join-Path $Out "shots\p$n-$($f.Name)") }
    Copy-Item (Join-Path $copies "p$n\nhllegacy_p$n*.log") $Out -ErrorAction SilentlyContinue
}
$code = if ($failure) { Complete-Rig -Failure $failure -Setup:$setup } else { Complete-Rig }
& (Join-Path $PSScriptRoot "online_test.ps1") -Stop | Out-Null
Start-Sleep 1
foreach ($f in "matchserver.log", "gmconnected.db", "gmconnected.db-wal") { Copy-Item (Join-Path $run $f) $Out -ErrorAction SilentlyContinue }
exit $code
