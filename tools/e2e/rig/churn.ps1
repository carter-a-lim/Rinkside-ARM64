# otp_match.ps1 -Churn "<step>; <step>; ...": players join, leave and come back during one match, in
# the order given. Dot-sourced by the rig (its helpers: JoinAs, LogFrom, Send, Feed, Until, Say).
#   join <n> <seat>[, <n> <seat>...]   those copies press Join at once; each must play
#   press <n> <seat>                   presses Join and goes on
#   over                               the match may end from here on (its last players leave)
#   look <n> <seconds>                 its window, photographed twice a second (after press: what a join shows)
#   refused <n> <seat> <text>          its Join must be refused, saying <text>
#   leave <n>[, <n>...]                leaves by the pause menu, together; each must be back in the menus
#   kill <n>                           its game is killed; boot <n> starts it again, to the main menu
#   menu <n>                           that copy must get back to the menus by itself (A for popups)
#   lobby <n>                          from the main menu to the Team Play Lobby (the menus take buttons)
#   repause <n>                        opens the pause menu, resumes, and must open it again
#   chat <n>                           says a line, which everybody else who plays must get
#   pause <n>                          START right after the next goal (NHL_TEST_GOALS), and leaves the pause open
#   paused <n>                         the match must stand still at a faceoff there (NHL_TEST_FACEOFF_PAUSE)
#   break <seconds>                    the next intermission must begin within that long
#   skip <n>                           the players press A through the next intermission; its screen must be gone from
#                                      spectator <n> once play goes on
#   live <seconds>                     play must go on within that long for everybody who plays
#   watch <n>[, <n>...]                those copies press Spectate at once; each must come level with the match
#   switch <n>                         presses the launcher's Spectate while its game watches a match it came to by "room <n>
#                                      watch": it must leave that one by itself and come level with the match asked for
#   scouting <n> <home> <away>         Club Scouting in <n>'s next intermission or end menu must list that many humans
#   ask <n>                            Spectate with its game closed (kill <n> before); boot <n> and seen <n>
#                                      then expect the match on its screen by itself
#   cameras <n>                        goes through every camera with RB, each photographed; the game must use it and draw a match
#   aim <n> <seconds>                  its main camera must look at the puck for that long (needs -Env "NHL_CAM_PROBE=1")
#   dropin <n> <seat>                  a spectator opens the chooser (BACK), takes that position and must play
#   menudrop <n> <seat>                as dropin, by the spectator menu's Drop In row
#   unwatch <n>                        Stop Spectating in the spectator's menu (START); must be back in the menus
#   room <n> row|watch|full|drop [<seat>]   in the game's own menus: the Team Play Lobby, Player1 in the match >
#                                      Spectate Game Session (row), or Join Game Session and its question
#                                      (full: the question of a full match, whose first answer is Spectate)
#   won <n>                            every opponent left: the win card with the XP, closed with A
#   wait <seconds>
#   finish <seconds>                   plays the match to its end, then photographs every window for that long (XP cards);
#                                      menu <n> then takes a spectator back to the menus
# A step fails the run at once: a copy out of step, a join that never comes in, a black screen.
$script:churnLeft = @{}
$script:churnBoot = @{}   # each log's size at the last boot
$script:churnPress = 0   # when a booting copy gets its next A
$script:churnEnd = @{}   # each log's size as "finish" began: the menus after it, not before
$script:churnBeen = @{}   # in a match before
$script:churnLive = @{}
function CopyProcess([int]$n) {
    Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*nhllegacy_p$n.log*" }
}
function PlayingNow { @($copyList | Where-Object { $churnIn[$_] }) }
# Skates everyone who plays, and looks for a copy out of step.
function ChurnTick {
    Check
    foreach ($n in PlayingNow) {
        if ($churnHold[$n]) { continue }
        if (-not $feedQ[$n].Count) { $script:feedQ[$n] = @($moves[(($n - 1) % 2) + 1] + @("wait 1760")) }
        Feed $n
    }
    if ($clock.Elapsed.TotalSeconds -lt $script:churnLook) { return }
    $script:churnLook = $clock.Elapsed.TotalSeconds + 3
    # A dead puck's last bit (below) shows here too, until the faceoff: 20 s covers the wait for one.
    if (@(DesyncSpells (Join-Path $test "blaze\blaze.log") | Where-Object { $_ -gt 20000 }).Count) { throw "a copy is out of step at the relay (DESYNC)" }
    foreach ($n in $copyList) {
        $text = LogFrom $n ([long]$churnFrom[$n])
        # Whole lines only, and from where these end: a "play is stopped" between two reads was lost (run ch3).
        $text = $text.Substring(0, $text.LastIndexOf("`n") + 1)
        $script:churnFrom[$n] = [long]$churnFrom[$n] + [Text.Encoding]::UTF8.GetByteCount($text)
        # In live play only: the tick after the rig's own whistle can put a joined copy a last bit apart until the next
        # faceoff (the game's stoppages do not, run dp3).
        foreach ($m in [regex]::Matches($text, "play is (live|stopped)|\[observer\] sync mismatch.*mine tag \d+ state (\S+), theirs tag \d+ state (\S+)")) {
            if ($m.Groups[1].Success) { $script:churnLive[$n] = $m.Groups[1].Value -eq "live"; continue }
            if ($churnLive[$n] -and $m.Groups[2].Value -ne $m.Groups[3].Value -and $Env -notmatch "NHL_PROBE") { throw "Player$n is out of step: $($m.Value)" }
        }
        if ($churnIn[$n] -and $text -match "\[chat\] match over") { throw "Player$n lost the match while playing" }
    }
}
# How long (ms) each copy the relay saw out of step stayed so: until it was back, else until now.
function DesyncSpells([string]$log) {
    $open = @{}
    foreach ($m in Select-String -Path $log -Pattern '"ts_ms":(\d+).*DESYNC .*?slot (\d+)(?:\]\])? (out of step|back in step|left while)' -ErrorAction SilentlyContinue) {
        $g = $m.Matches[0].Groups
        if ($g[3].Value -eq "out of step") { if (-not $open[$g[2].Value]) { $open[$g[2].Value] = [long]$g[1].Value } }
        elseif ($open[$g[2].Value]) { [long]$g[1].Value - $open[$g[2].Value]; $open.Remove($g[2].Value) }
    }
    foreach ($t in $open.Values) { [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() - $t }
}
function ChurnUntil([string]$what, [int]$max, [scriptblock]$cond) {
    $end = $clock.Elapsed.TotalSeconds + $max
    while (-not (& $cond)) {
        if ($clock.Elapsed.TotalSeconds -ge $end) {
            foreach ($n in $copyList) { try { WindowShot $n "stuck" } catch { } }
            throw "no $what after $max s"
        }
        ChurnTick; Start-Sleep -Milliseconds 250
    }
}
# The front end draws its menus' background again once a match is really left; a copy on a black screen
# never does. A clears the popups on the way ("lost connection").
function ChurnMenu([int]$n, [long]$from, [string[]]$press = @("A")) {
    $script:churnBeen[$n] = $true
    $script:churnTap = $clock.Elapsed.TotalSeconds + 6
    ChurnUntil "menus on Player$n" 60 {
        if ($clock.Elapsed.TotalSeconds -ge $churnTap) { Send $n $press; $script:churnTap = $clock.Elapsed.TotalSeconds + 5 }
        # The menu itself, or the Team Play room a player came from: the background alone also loads on a
        # screen that stays black (run uw1).
        (LogFrom $n $from) -match "(?s)^(?=.*nhlmainmenubackground\.big)(?=.*(loadMenuData mainMenuItems|lobby\\room\.big)).*nhlmainmenubackground\.big.*\[ion\.state\.MenuState\] ::Activate"
    }
    Say "Player$n is back in the menus"
}
function ChurnPlays([int]$n, [long]$from) { (LogFrom $n $from) -match "\[midjoin\] record \d+: team \d entry \d is Player$n's \(slot \d+, this copy\)" }
function ChurnRepause([int]$n) {
    $menu = "\[asset-open\] \S*\\limitedpausemenu\.big[\s\S]*Flow menu change: true"
    $script:churnHold[$n] = $true; $script:feedQ[$n] = @()
    foreach ($k in 1..3) {
        $at = LogSize $n
        ChurnUntil "live play" 60 { (LogFrom $n $at) -match "\[test-events\] record \d+: play is live" }
        $at = LogSize $n
        Send $n @("wait 300", "START")
        ChurnUntil "pause menu number $k on Player$n" 5 { (LogFrom $n $at) -match "Screen Stack = game/screens/blank,game/screens/pause/limitedPauseMenu" }
        Send $n @("wait 1500", "A")
    }
    $script:churnHold[$n] = $false
    Say "Player$n paused and resumed 3 times"
}
function ChurnLeave([int[]]$who) {
    $shared = "Handle_OnlineOverlay :: sAction = SHOW sData = 1\|"
    $menu = "\[asset-open\] \S*\\limitedpausemenu\.big[\s\S]*Flow menu change: true"
    $from = @{}
    foreach ($n in $who) {
        $script:churnIn[$n] = $false; $script:feedQ[$n] = @()
        for ($try = 1; ; $try++) {
            if ($try -gt 5) { WindowShot $n "stuck"; throw "Player$n never reached the quit prompt" }
            # The pause menu opens in live play only.
            $at = LogSize $n
            ChurnUntil "live play" 60 { (LogFrom $n $at) -match "\[test-events\] record \d+: play is live" }
            $at = LogSize $n
            Send $n @("START", "wait 500", "shot p$($n)_leave_$try")
            $end = $clock.Elapsed.TotalSeconds + 4
            while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $at) -notmatch $menu) { ChurnTick; Start-Sleep -Milliseconds 150 }
            if ((LogFrom $n $at) -notmatch $menu) { continue }   # a stoppage's own screen was up, or the shared pause
            $at = LogSize $n
            Send $n @("wait 500", "DOWN", "wait 300", "A")
            $end = $clock.Elapsed.TotalSeconds + 4
            while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $at) -notmatch "Flow popup change: true") { ChurnTick; Start-Sleep -Milliseconds 150 }
            if ((LogFrom $n $at) -match "Flow popup change: true") { break }
        }
    }
    foreach ($n in $who) { $from[$n] = LogSize $n }
    # Yes is above the highlighted No; an UP while the prompt still slides in is lost, so again if need be.
    foreach ($n in $who) { Send $n @("wait 2500", "UP", "wait 600", "A") }
    $end = $clock.Elapsed.TotalSeconds + 7
    while ($clock.Elapsed.TotalSeconds -lt $end) { ChurnTick; Start-Sleep -Milliseconds 150 }
    # The UP lost all the same: he answered No and plays on.
    foreach ($n in $who) { if ((LogFrom $n $from[$n]) -match "Resume Game") { Say "Player$n answered No; again"; ChurnLeave $n } }
    Say "Player$($who -join ' and Player') left by the pause menu"
    foreach ($n in $who) { ChurnMenu $n $from[$n] @("UP", "wait 400", "A") }
}
function ChurnCameras([int]$n) {
    foreach ($k in 1..4) {
        $at = LogSize $n
        Send $n @("RB")
        # The last one: a replay or cut-in may show between.
        $is = "(?s).*\[observer\] camera: ([^\r\n]+?) is id (\d+), asked \2\b"
        ChurnUntil "camera change $k on Player$n (the id it asked for)" 15 { (LogFrom $n $at) -match $is }
        $null = (LogFrom $n $at) -match $is
        $name, $id = $Matches[1], $Matches[2]
        $at = LogSize $n
        $until = $clock.Elapsed.TotalSeconds + 3.5
        while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 250 }
        WindowShot $n ("camera_{0}_{1}" -f $k, ($name -replace "\W", ""))
        # A camera at a player who is not on the ice draws an empty picture (about 80 draws a frame).
        $draws = @([regex]::Matches((LogFrom $n $at), "draws/frame=(\d+)") | ForEach-Object { [int]$_.Groups[1].Value })
        if ($draws.Count -and $draws[-1] -lt 300) { throw "Player$n's $name camera shows nothing ($($draws -join ', ') draws a frame)" }
        Say "Player$n's camera: $name (id $id, $($draws -join ', ') draws a frame)"
    }
}
# Opens the spectator menu and presses the row above Stop Spectating, which must be $row.
function ChurnMenuRow([int]$n, [string]$row) {
    $at = LogSize $n
    Send $n @("START")
    ChurnUntil "spectator menu on Player$n" 10 { (LogFrom $n $at) -match "\[spectator-menu\] open" }
    Start-Sleep -Milliseconds 600
    Send $n @("UP", "wait 500", "UP", "wait 500")
    Start-Sleep -Milliseconds 1400; WindowShot $n ("spectator_menu_" + ($row -replace " ", "_"))
    Send $n @("A")
    ChurnUntil "$row on Player$n" 10 { (LogFrom $n $at) -match "\[spectator-menu\] $row" }
}
function ChurnUnwatch([int]$n) {
    $at = LogSize $n
    Send $n @("START")
    ChurnUntil "spectator menu on Player$n" 10 { (LogFrom $n $at) -match "\[spectator-menu\] open" }
    Start-Sleep -Milliseconds 600; WindowShot $n "spectator_menu"
    Send $n @("UP", "wait 500")   # the last row, from the first
    Start-Sleep -Milliseconds 900; WindowShot $n "spectator_menu_stop"
    Send $n @("A")
    ChurnUntil "Stop Spectating on Player$n" 10 { (LogFrom $n $at) -match "\[spectator-menu\] Stop Spectating" }
    ChurnMenu $n $at
}
function ChurnRoom([int]$n, [string]$how, [string]$seat, [int]$i) {
    # A Y while the main menu still comes up after a match is lost.
    $until = $clock.Elapsed.TotalSeconds + 8
    while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 250 }
    ToRoom $n
    Start-Sleep 2; WindowShot $n "room$($i)_1"   # the row's label is the room script's, every 500 ms
    # Once he has been in a match his own row comes first (a club tag before his name).
    if ($churnBeen[$n]) { Send $n @("DOWN"); Start-Sleep -Milliseconds 700 }
    $script:churnBeen[$n] = $true
    Go "Player$n's game menu" $n @("A") "\[asset-open\] \S*\\actionpopup\.big"
    Start-Sleep 1; WindowShot $n "room$($i)_2_member"
    $from = LogSize $n
    if ($how -eq "row") {
        Send $n @("DOWN", "wait 600", "A")
    } else {
        Go "Player$n's question" $n @("A") "Flow popup change: true"
        Start-Sleep 1; WindowShot $n "room$($i)_3_question"
        # Drop In, Spectate, Cancel; with no open position (RINKSIDE_TEST_FULL=1) Spectate comes first.
        if ($how -eq "watch") { Send $n @("DOWN", "wait 600", "A") } else { Send $n @("A") }
    }
    if ($how -eq "drop") {
        ChurnUntil "position chooser on Player$n" 90 { (LogFrom $n $from) -match "\[seat\] choosing|\[seat\] joined from the game browser" }
        Start-Sleep 2
        if (-not (PickSeat $n $seat "p$($n)_room$i")) { throw "Player$n's chooser never reached $seat" }
        ChurnUntil "hand-over to Player$n" 150 { ChurnPlays $n $from }
        $script:churnIn[$n] = $true; $script:churnJoins++
    } else {
        ChurnUntil "match on Player$n's screen" 120 { (LogFrom $n $from) -match "\[observer\] caught up" }
        if ((LogFrom $n $from) -match "\[seat\] choosing") { throw "Player$n asked to watch and was shown the position chooser" }
    }
}
function Churn {
    $script:churnIn = @{ 1 = $true; 2 = $true }; $script:churnHold = @{}
    $script:churnFrom = @{}; $script:churnLook = 0
    foreach ($n in $copyList) { $script:churnFrom[$n] = LogSize $n }
    $game = (LogMatch (Join-Path $test "blaze\blaze.log") "game (\d+): play started").Groups[1].Value
    foreach ($n in @($copyList | Where-Object { $_ -gt 2 })) {
        ChurnUntil "sign-in of Player$n" 90 { Blaze "Player$($n): logged in" }
    }
    $signed = $clock.Elapsed.TotalSeconds
    ChurnUntil "main menus" 40 { $clock.Elapsed.TotalSeconds - $signed -ge 10 }
    $i = 0
    foreach ($step in @($Churn -split ";" | ForEach-Object { $_.Trim() } | Where-Object { $_ })) {
        $i++
        Say "step ${i}: $step"
        $verb, $rest = $step -split "\s+", 2
        $began = $clock.Elapsed.TotalSeconds
        switch ($verb) {
            { $_ -in "join", "press" } {
                $asked = @{}
                foreach ($j in $rest -split ",") {
                    $n, $seat = $j.Trim() -split "\s+"
                    $asked[[int]$n] = LogSize $n
                    for ($try = 1; ; $try++) {   # the seat may still be the leaver's for a moment
                        $answer = JoinAs "Player$n" $game $seat
                        if ($answer -like "ok*") { break }
                        if ($try -ge 15) { throw "Player$n's join ($seat) was refused: $answer" }
                        $until = $clock.Elapsed.TotalSeconds + 2
                        while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 200 }
                    }
                }
                if ($verb -eq "join") {
                    foreach ($n in @($asked.Keys)) {
                        ChurnUntil "hand-over to Player$n" 150 { ChurnPlays $n $asked[$n] }
                        $script:churnIn[$n] = $true
                    }
                    $script:churnJoins += $asked.Count
                    Say ("in after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
                }
            }
            "watch" {
                $asked = @{}
                foreach ($n in $rest -split "," | ForEach-Object { [int]$_ }) {
                    $asked[$n] = LogSize $n
                    $answer = JoinAs "Player$n" $game -Watch
                    if ($answer -notlike "ok*") { throw "Player$n's Spectate was refused: $answer" }
                }
                foreach ($n in @($asked.Keys)) {
                    ChurnUntil "match on Player$n's screen" 120 { (LogFrom $n $asked[$n]) -match "\[observer\] caught up" }
                }
                Say ("watching after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
            }
            "skip" {
                $n = [int]$rest; $from = LogSize $n; $screens = "coachFeedback|GameScoutingReportScreen|[pP]auseMenu"
                $top = { $m = [regex]::Matches((LogFrom $n $from), "Screen Stack = (\S+)"); if ($m.Count) { $m[$m.Count - 1].Groups[1].Value } }
                ChurnUntil "intermission screen on Player$n" 260 { (& $top) -match $screens }
                WindowShot $n "skip$($i)_up"
                $players = @(PlayingNow); $at = 0
                foreach ($p in $players) { $script:churnHold[$p] = $true }
                ChurnUntil "end of the intermission on Player$n" 60 {
                    if ($clock.Elapsed.TotalSeconds -ge $at) { foreach ($p in $players) { Send $p @("A") }; Set-Variable at ($clock.Elapsed.TotalSeconds + 1) -Scope 1 }
                    (LogFrom $n $from) -match "tapping A[\s\S]*SITCOM 10 -> 1 "
                }
                foreach ($p in $players) { $script:churnHold[$p] = $false }
                Say ("the players were back after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
                try { ChurnUntil "intermission screen closed on Player$n" 6 { (& $top) -notmatch $screens } }
                finally { WindowShot $n "skip$($i)_play" }
            }
            "switch" {
                $n = [int]$rest; $from = LogSize $n
                $answer = JoinAs "Player$n" $game -Watch
                if ($answer -notlike "ok*") { throw "Player$n's Spectate was refused: $answer" }
                ChurnUntil "switch to the other match on Player$n" 180 {
                    (LogFrom $n $from) -match "leaving the match on the screen for another[\s\S]*\[observer\] off: [\s\S]*watch game \d+ \(\w*\): joined[\s\S]*\[observer\] caught up"
                }
                WindowShot $n "switch$i"
                Say ("switched after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
            }
            "scouting" {
                $n, $teams = $rest -split "\s+"; $n = [int]$n; $from = LogSize $n; $script:churnHold[$n] = $true
                # A closes Coach Feedback and the XP card; the pause menu comes after them.
                $script:churnTap = 0
                ChurnUntil "pause menu of an intermission or the end on Player$n" 260 {
                    $m = [regex]::Matches((LogFrom $n 0), "Screen Stack = (\S+)"); $top = if ($m.Count) { $m[$m.Count - 1].Groups[1].Value }
                    if ($top -match "coachFeedback$|ProgressReportScreen$" -and $clock.Elapsed.TotalSeconds -ge $churnTap) { Send $n @("A"); $script:churnTap = $clock.Elapsed.TotalSeconds + 3 }
                    $top -match "PauseMenuScreen$"
                }
                # Club Scouting is three rows below Resume Game, which is off at the end. A press lost while the menu slides
                # in opens Box Score, the same screen on another page: RT goes through its pages.
                Start-Sleep -Milliseconds 2000; WindowShot $n "scouting$($i)_menu"
                Send $n $(if ($churnEnd[$n]) { @("DOWN", "wait 300", "DOWN", "wait 300", "A") } else { @("DOWN", "wait 300", "DOWN", "wait 300", "DOWN", "wait 300", "A") })
                Start-Sleep -Milliseconds 2600
                for ($k = 0; $k -lt 4 -and (LogFrom $n $from) -notmatch "club scouting: \d+ humans"; $k++) { Send $n @("RT"); Start-Sleep -Milliseconds 1200 }
                Start-Sleep -Milliseconds 800; WindowShot $n "scouting$($i)_1"
                Send $n @("RT"); Start-Sleep -Milliseconds 1200; WindowShot $n "scouting$($i)_2"   # the other team
                $script:churnHold[$n] = $false
                foreach ($t in 0, 1) {
                    $listed = [regex]::Matches((LogFrom $n $from), "club scouting: (\d+) humans on team $t") | Select-Object -Last 1
                    if (-not $listed) { throw "Player$n never got to club scouting (team $t)" }
                    if ($listed.Groups[1].Value -ne $teams[$t]) { throw "Player$n's club scouting lists $($listed.Groups[1].Value) of $($teams[$t]) on team $t" }
                }
                Say "Player$n's club scouting lists everyone"
            }
            "ask" {
                $answer = JoinAs "Player$rest" $game -Watch
                if ($answer -notlike "ok*") { throw "Player$rest's Spectate with no game open: $answer" }
            }
            "seen" { ChurnUntil "match on Player$rest's screen" 120 { (LogFrom ([int]$rest) $churnBoot[[int]$rest]) -match "\[observer\] caught up" } }
            "cameras" { ChurnCameras ([int]$rest) }
            "aim" {
                $n, $seconds = $rest -split "\s+"; $at = LogSize ([int]$n)
                $aim = { ,@([regex]::Matches((LogFrom ([int]$n) $at), "\[cam-probe\] aim: .* off (\d+) deg") | ForEach-Object { [int]$_.Groups[1].Value }) }
                ChurnUntil "$seconds s of play on Player$n's camera" ([int]$seconds + 120) { (& $aim).Count -ge [int]$seconds }
                WindowShot ([int]$n) "aim$i"
                $off = & $aim; $median = @($off | Sort-Object)[[int][Math]::Floor($off.Count / 2)]
                Say "Player$n's camera is $median deg off the puck (each second: $($off -join ' '))"
                if ($median -gt 30) { throw "Player$n's camera does not look at the puck: $median deg off" }
            }
            "dropin" {
                $n, $seat = $rest -split "\s+"; $n = [int]$n; $from = LogSize $n
                Send $n @("BACK")
                ChurnUntil "position chooser on Player$n" 10 { (LogFrom $n $from) -match "\[seat\] choosing" }
                if (-not (PickSeat $n $seat "p$($n)_drop$i")) { throw "Player$n's chooser never reached $seat" }
                ChurnUntil "hand-over to Player$n" 150 { ChurnPlays $n $from }
                $script:churnIn[$n] = $true
                $script:churnJoins++
                Say ("dropped in after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
            }
            "menudrop" {
                $n, $seat = $rest -split "\s+"; $n = [int]$n; $from = LogSize $n
                ChurnMenuRow $n "Drop In"
                ChurnUntil "position chooser on Player$n" 10 { (LogFrom $n $from) -match "\[seat\] choosing" }
                if (-not (PickSeat $n $seat "p$($n)_menudrop$i")) { throw "Player$n's chooser never reached $seat" }
                ChurnUntil "hand-over to Player$n" 150 { ChurnPlays $n $from }
                $script:churnIn[$n] = $true
                $script:churnJoins++
                Say ("dropped in by the menu after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
            }
            "room" {
                $who, $how, $seat = $rest -split "\s+"
                ChurnRoom ([int]$who) $how $seat $i
                Say ("in after {0:0} s" -f ($clock.Elapsed.TotalSeconds - $began))
            }
            "unwatch" { ChurnUnwatch ([int]$rest) }
            "leave" { ChurnLeave @($rest -split "," | ForEach-Object { [int]$_ }) }
            "kill" {
                CopyProcess $rest | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
                $script:churnIn[[int]$rest] = $false
            }
            "boot" {
                $n = [int]$rest
                Copy-Item (LogOf $n) (Join-Path $Out "nhllegacy_p$($n)_before_step$i.log") -ErrorAction SilentlyContinue
                $token = (Invoke-RestMethod "http://127.0.0.1:8470/api/login" -Method Post -ContentType "application/json" -TimeoutSec 10 `
                    -Body (@{ username = "Player$n"; password = "online-test" } | ConvertTo-Json)).token
                Remove-Item (LogOf $n) -ErrorAction SilentlyContinue
                $from = LogSize $n   # not 0: a game killed just now still holds its log, and the next one adds to it
                & (Join-Path $PSScriptRoot "..\online_local.ps1") -GameRoot $GameRoot -Exe $Exe -Count $n -Only $n -DevPad -Accounts (("," * ($n - 1)) + $token) | Out-Null
                $script:churnFrom[$n] = $from; $script:churnBoot[$n] = $from
                ChurnUntil "main menu on Player$n" 90 {
                    # The title, a new profile's questions. One at a time: the pad plays them in order, so any
                    # left over would hold back the next step's buttons.
                    if ($clock.Elapsed.TotalSeconds -ge $script:churnPress) { Send $n @("A"); $script:churnPress = $clock.Elapsed.TotalSeconds + 3 }
                    (LogFrom $n $from) -match "\[ion\.state\.MenuState\] ::Activate"
                }
                $until = $clock.Elapsed.TotalSeconds + 8
                while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 250 }
            }
            "repause" { ChurnRepause ([int]$rest) }
            "finish" {
                $playing = PlayingNow
                $from = @{}; foreach ($n in $playing) { $from[$n] = LogSize $n }
                $over = @{}; foreach ($n in $copyList) { $over[$n] = LogSize $n }
                foreach ($n in $copyList) { $script:churnIn[$n] = $false }
                ChurnUntil "end of the match" 1500 {
                    foreach ($n in $playing) {
                        if (-not $feedQ[$n].Count) { $script:feedQ[$n] = @($moves[(($n - 1) % 2) + 1] + @("wait 1760")) }
                        Feed $n
                    }
                    @($playing | Where-Object { (LogFrom $_ $from[$_]) -notmatch "\[chat\] match over" }).Count -eq 0
                }
                foreach ($n in $copyList) { $script:churnEnd[$n] = $over[$n] }
                for ($k = 0; $k -lt [int]$rest / 4; $k++) {
                    foreach ($n in $copyList) { WindowShot $n ("finish_{0:00}" -f $k) }
                    if ($k % 3 -eq 2) { foreach ($n in $playing) { Send $n @("A") } }   # the end screens, one by one
                    Start-Sleep -Seconds 4
                }
            }
            "over" { foreach ($n in $copyList) { $script:churnIn[$n] = $false } }
            "look" {
                $n, $seconds = $rest -split "\s+"
                for ($k = 0; $k -lt 2 * [int]$seconds; $k++) {
                    WindowShot ([int]$n) ("look_{0}_{1:000}" -f $i, $k)
                    ChurnTick
                    Start-Sleep -Milliseconds 350
                }
            }
            "refused" {
                $n, $seat, $why = $rest -split "\s+", 3
                $answer = JoinAs "Player$n" $game $seat
                if ($answer -notmatch "refused.*$([regex]::Escape($why))") { throw "Player$n's join was not refused with '$why': $answer" }
                Say "Player$n's join was refused: $answer"
            }
            "menu" {
                $n = [int]$rest
                ChurnMenu $n $(if ($churnEnd[$n]) { $churnEnd[$n] } else { 0 })
                # The match's last message ("Your opponent has left the match") stays up over the main menu until A.
                Start-Sleep 3; WindowShot $n "menu$i"
                ChurnUntil "message closed on Player$n's main menu" 20 {
                    $open = [regex]::Matches((LogFrom $n 0), "Flow popup change: (true|false)")
                    if (-not $open.Count -or $open[$open.Count - 1].Groups[1].Value -eq "false") { return $true }
                    Send $n @("A"); Start-Sleep 2; $false
                }
            }
            "lobby" {   # the menus take the pad: up to the Team Play Lobby
                $until = $clock.Elapsed.TotalSeconds + 8
                while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 250 }
                ToRoom ([int]$rest)
            }
            "chat" {   # a player's line reaches everybody else who plays
                $n = [int]$rest; $from = @{}
                $others = @(PlayingNow | Where-Object { $_ -ne $n }); foreach ($m in $others) { $from[$m] = LogSize $m }
                Send $n @("say hello from the rig")
                ChurnUntil "Player$n's chat line on $($others -join ', ')" 20 {
                    @($others | Where-Object { (LogFrom $_ $from[$_]) -notmatch "\[chat\] line from Player$n" }).Count -eq 0 }
            }
            "pause" {   # the shared pause: START in a stoppage
                $n = [int]$rest; $from = LogSize $n; $script:churnHold[$n] = $true; $script:feedQ[$n] = @()
                ChurnUntil "goal" 240 { (LogFrom $n $from) -match "\[test-events\] record \d+: shot by[\s\S]*play is stopped" }
                Send $n @("START")
                ChurnUntil "pause" 20 { (LogFrom $n $from) -match "Handle_OnlineOverlay :: sAction = SHOW sData = (\S+)" }
                $null = (LogFrom $n $from) -match "Handle_OnlineOverlay :: sAction = SHOW sData = (\S+)"
                Say "pause overlay $($Matches[1]) on Player$n"
                $script:churnHold[$n] = $false
            }
            "paused" {
                $n = [int]$rest; $from = LogSize $n
                ChurnUntil "pause" 120 { (LogFrom $n $from) -match "\[test-events\] record \d+: pause at faceoff" }
            }
            "live" {   # play goes on for everybody who plays
                $playing = PlayingNow; $from = @{}; foreach ($m in $playing) { $from[$m] = LogSize $m }
                ChurnUntil "live play on $($playing -join ', ')" ([int]$rest) {
                    @($playing | Where-Object { (LogFrom $_ $from[$_]) -notmatch "\[test-events\] record \d+: play is live" }).Count -eq 0 }
            }
            "won" {   # every opponent left: the card with the XP, and A back to the menus
                $n = [int]$rest; $from = 0
                ChurnUntil "the win card on Player$n" 60 { (LogFrom $n 0) -match "\[level-card\] shown over" }
                $script:churnHold[$n] = $true; $script:feedQ[$n] = @()   # its own play moves would press A on the card
                ChurnUntil "the XP on Player$n's card" 30 { (LogFrom $n 0) -match "\[level-card\] bar done" }
                $from = LogSize $n
                WindowShot $n "won"
                Send $n @("A")
                ChurnUntil "the card closed" 15 { (LogFrom $n $from) -match "\[level-card\] closed" }
                Start-Sleep 2; WindowShot $n "after_won"
            }
            "break" {   # the next intermission has begun on a copy that plays
                $n = @($copyList | Where-Object { $churnIn[$_] })[0]; $from = LogSize $n
                ChurnUntil "intermission" ([int]$rest) { (LogFrom $n $from) -match "Handle_OnlineOverlay :: sAction = SHOW sData = 1\|" }
            }
            "wait" {
                $until = $clock.Elapsed.TotalSeconds + [double]$rest
                while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 250 }
            }
            default { throw "unknown step: $step" }
        }
    }
    $until = $clock.Elapsed.TotalSeconds + 15
    while ($clock.Elapsed.TotalSeconds -lt $until) { ChurnTick; Start-Sleep -Milliseconds 250 }
    Say "every step done: $churnJoins joins"
    $script:churnDone = $true
}
