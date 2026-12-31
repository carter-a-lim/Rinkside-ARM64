# Unattended two-copy Online Team Play match on this PC: starts the local servers and
# two game copies (tools\e2e\online_test.ps1 -Otp), drives both through
# Y > Team Play Lobby with the scripted pads (shared/diagnostics/dev_pad.cpp), P1
# creates a session, P2 joins it, they pick opposite sides, ready up, and play for
# -Seconds. Then everything is stopped and the logs, probe digests
# (probe_digest_<pid>.csv, NHL_PROBE=1) and screenshots are copied to -Out.
#
# Usage (from the repo root):
#   powershell -ExecutionPolicy Bypass -File tools\e2e\otp_match.ps1 -Out <dir>
#   -Exe <path>        game program, relative to the repo (default: the optimized build)
#   -GameRoot <dir>    game files (default: the game\ junction beside -Exe)
#   -Seconds <n>       seconds of play after the intro (default 60; 180 with -Observer)
#   -Env <k=v,...>     extra environment for both copies, e.g. NHL_PROBE=1,NHL_DET_SYNCJOBS=1
#                      (every copy runs at NHL_FPS_CAP=60 unless -Env sets it)
#   -Lock <file>       game window lock, created exclusively before launch and deleted at
#                      the end (default %TEMP%\RinkSide-game-run.lock; "" = none)
#   -Budget <s>        stop everything when the run (from taking the lock) reaches this
#                      many seconds (default 570)
#   -Versus            an Online Versus match on the dedicated relay instead: both copies search
#                      Ranked Quick Match (Online Versus Play), are matched, then Advance through
#                      Select Teams and Select Jerseys (online_test.ps1 -VersusRelay). With
#                      -PeriodMinutes 1 a whole match takes a few minutes. Set
#                      The patched 2-player comm is on by default (NHL_VERSUS_REPEAT=0 off).
#   -Observer          also a third copy that watches (documentation/archive/netcode-research/observer-spec.md
#                      section 12): Blaze and the relay get a random observer key
#                      (NHL_DEDICATED_OBSERVER_KEY), the rig mints an observer for Player1's
#                      game (C1) and starts copy 3 at 127.0.0.4 (profile out\online-local\p3)
#                      with C4's env and -Env. It walks its own menus: no pad presses. Its
#                      probe digests are compared with the players' (digest_p*_p*.txt in -Out).
#                      Default -Budget 660.
#   -ObserverJoinAt <s> start the observer this many seconds into play (a mid-match join)
#                      instead of right after P2 joins the session
#   -WatchAt <s>       the website Watch path instead (spectating-test-plan.md 5.1): a third
#                      player copy (Player3) signs in and waits in the main menu; this many
#                      seconds into play the rig signs in to the match server as Player3 and
#                      presses Watch on the game, so the copy spectates through Blaze (C8) with
#                      no NHL_OBSERVER. Its digests are compared as -Observer's are.
#   -PeriodMinutes <n> every game's period length (Blaze's NHL_TEST_PERIOD_LENGTH): 1 makes a
#                      whole match a few minutes, for period ends and the final horn
#   -Tunnel            the copies' peer traffic, voice chat and invites through the match
#                      server's game tunnel, as online (online_test.ps1 -Tunnel)
#   -Slots             blue/green servers (online_test.ps1 -Slots): a redirector, Blaze slot a,
#                      the match server's api and tunnel processes
#   -SwitchAt <s>      with -Slots (implied): a stand-in game (tools/tests/test_slot_client.cs) holds a
#                      game on slot a (another match still on) and slot b starts while the match
#                      loads; this many seconds into play the redirector points at slot b and slot a
#                      drains, as tools/deploy/blaze_deploy.sh does. After -Seconds more of play
#                      (default 20) both players leave the match from the pause menu; with -ToEnd
#                      they play it to the end instead (a release check: 10-30 min). Then P1 tries
#                      to create a session on slot a (refused), the stand-in leaves, slot a exits,
#                      the copies close (once both showed the scorebug notice) and a fresh one
#                      (Player3, booted at the switch and held at the title) signs in, to slot b.
#                      Window captures land in <Out>\shots\p<N>_win_*.png.
#   -Leave             after -Seconds of play, both players leave from the online pause menu
#                      (Resume Game, Exit: DOWN, A must reach the quit prompt; p<N>_pause.png
#                      shows the menu): fails if Exit is missing from it
#   -ToEnd             play until the match ends (both reports in), at most -Seconds; with
#                      -PeriodMinutes 1
#   -BlazeApi          the Blaze server's keyed HTTP API on and the match server's --blaze-api to it
#                      (online_test.ps1 -BlazeApi): the EASHL line (lobby card, level card); with -Database
#   -PostGame <n>      with -ToEnd: after the end, n rounds of (window capture p<N>_win_post_<i>, pad shot p<N>_post_<i>, A) 4 s apart on
#                      both copies (the post-game screens, e.g. a level up)
#   -Direct            (implies -Versus, -Tunnel) the matched pair plays peer hosted over the direct path
#                      (online/client/network/direct_path.h): Blaze's PeerFarMs 0 (RINKSIDE_PEER_FAR_MS)
#                      makes it pick peer hosted whenever the direct probe answers, and NHL_DIRECT=force
#                      sends direct on this PC (where the tunnel is as fast). Checks Blaze chose peer
#                      hosted and both copies sent game traffic direct. Use with -ToEnd -PeriodMinutes 1.
#   -DirectCut <s>     (implies -Direct) the direct path dies <s> s into direct play on both copies
#                      (NHL_DIRECT_CUT_AFTER): both must go back through the tunnel and the match go on
#                      to its end with identical digests
#   -PeerTunnel        (implies -Versus, -Tunnel) the baseline for -Direct: Blaze VersusOnGameServer
#                      false (RINKSIDE_VERSUS_PEER=1) and NHL_DIRECT=0, so the pair plays peer hosted
#                      through the tunnel as before game servers and the direct path
#   -Afk               with -Versus or -Shootout: Player1 lets go of the controller in play and Player2 plays
#                      (online/client/match/afk_kick.h; -AfkSeconds <s>, default 30, is the limit players have 120 s of):
#                      Player1 must be warned, taken out and lose the match on the match server; Player2 must be told and win.
#   -Shootout          (implies -Versus) an Online Shootout match instead: Play > Online > Online
#                      Shootout, Ranked Quick Match; a whole match is a shootout (a few minutes).
#   -HandsOn <n>       a person plays Player<n> with a real controller (NHL_DEV_PAD_REAL=1 and
#                      NHL_INPUT_FOCUS=1 on every copy: the pad drives the window in front); the
#                      rig still walks the menus but sends that copy no play moves.
#   -ChatCheck         with -ToEnd (implied): text chat around the match (online/client/social/chat.h). In play
#                      both copies' global room must be closed and Player1's game line reach
#                      Player2; after the end the global room opens again, the game room carries
#                      a line both ways on the post-game screens, then Player2 presses A until it
#                      has left the game (chat cleared) and Player1's next line must not reach it.
#                      Window captures p<N>_win_chat_*.png.
#   -Database <conn>   PostgreSQL for Blaze (online_test.ps1 -Database): EASHL stats and levels
#   -ClassicMenu       the game files have the menus from before the revamp (#95): the lobby
#                      is Community > Lobby
#   -FullScreenMenu    the copies use the full-screen RinkSide menu (opt-in for players; -SessionGrid,
#                      -PointerMenu and -CustomLobby test it and turn it on). Without it they use the
#                      menu every player has by default: Player2 joins from the room's member row.
#   -JoinerStick       with -WatchAt and a mid-match join (documentation/online/mid-match-join.md): once the relay
#                      makes Player3 a player, Player3's pad skates the left stick around (~40 s)
#   -JoinerMenu        with -WatchAt: Player3 joins from its spectator controls (BACK, RIGHT to Home RW, A;
#                      screenshots p3_jm_*) 10 s after its copy plays live, and once it plays, opens
#                      the player pause menu and walks its items (screenshots p3_pm_*)
#   -RoomReentry       Player3 leaves the Team Play Lobby room and enters it again, by the main menu,
#                      straight from the room list and with A pressed twice, with Player1 and
#                      Player2 staying in it; the run fails if it does not get in or a popup comes up.
#   -RoomWays "<w>,.." with -RoomReentry: the ways in, in order: first [<ms>] (from the main menu, the
#                      first entry), menu, list, double <ms>, menu double <ms> (A twice, <ms> apart)
#   -RoomFormed        with -RoomReentry: Player3 first enters once Player1 and Player2 share a
#                      session, as in the 2026-12-20 "room is no longer available" report
#   -RoomCount         Player3 waits in the Team Play Lobby room while Player1 creates its lobby and
#                      Player2 joins it: Player3 must see one row, Player1's, labelled 1/12 then 2/12
#                      (Blaze's "band" lines). Window shots p3_win_count_one / p3_win_count_two.
#   -JoinFromLobby     with -WatchAt: instead of the website's Watch, Player3 goes to EASHL > Lobby >
#                      Team Play Lobby that many seconds into play, A on Player1 (listed in their match),
#                      Join Game Session, OK; its position chooser opens by itself and it takes Home RW
#                      (-ChooseSeat). Screenshots p3_lb_*. Blaze needs joins on (-Env
#                      RINKSIDE_TEST_SEAT=Nobody:H:RW, a seat nobody claims).
#   -ChooseSeat <seat> with -JoinFromLobby or -JoinerMenu: the position Player3 steers its chooser to
#                      (default H:RW): LEFT / RIGHT for the away / home team, DOWN through that team's
#                      open positions, by the copy's "[seat] choosing" lines (PickSeat), then A
#   -JoinSeat <seat>   with -WatchAt: Player3 presses Join as the launcher's or the F1 menu's Lobbies list
#                      does (POST /api/join {gameId, seat}) instead of Watch: "H:RW", or "any" (the
#                      chooser opens in the match). Blaze needs joins on (-Env RINKSIDE_TEST_SEAT=Nobody:H:RW).
#                      -JoinPassword sends a lobby password; -JoinRefused <text> expects the server to
#                      refuse with that text (and Player3 never to play).
#   -RejoinAfterQuit   with -JoinSeat <seat> and -JoinerQuitAfter: a fourth copy (Player4) presses Join
#                      for the quitter's seat once the lobby list shows it open again (checked).
#   -ColdJoin          with -JoinSeat: Player3's game is closed when Join is pressed for it (as
#                      the launcher's Join with no game running), then started; it must take the
#                      join once signed in.
#   -SecondJoinDelay <s> with -SecondJoinLate: that many seconds after Player3 plays (default 0)
#   -Player2QuitAt <s> with a mid-match join: Player2's game is killed that many seconds into play
#   -LateFirstInput    one player's packets reach the relay 100 ms late, so the two players' first
#                      inputs land in different ticks (a joiner's copy must still pair them as the
#                      players' do: documentation/online/mid-match-join.md, "The start gate")
#   -SecondJoinLate    with -SecondJoiner: Player4 presses Join only once Player3 plays (its copy
#                      then starts from a checkpoint with Player3 in the match).
#   -SecondJoiner <seat> with -JoinSeat: a fourth copy (Player4) presses Join for <seat> at the same
#                      moment as Player3 ("any" for the chooser). The same seat as -JoinSeat: exactly
#                      one gets it, the other's chooser opens by itself and the rig takes its first
#                      open position (A); either way both must end up playing, in different slots.
#   -JoinerStrategy    with a mid-match join: 15 s after Player3 plays, Player3 and Player1 press the
#                      d-pad's strategy and line calls (UP, RIGHT, LEFT, DOWN, each twice) mid-play
#   -JoinerQuitAfter <s> with a mid-match join: this many seconds after Player3 plays, its game is
#                      killed (a joiner who quits or crashes mid-match: the relay drops the slot, Blaze
#                      counts a loss and the position opens again)
#   -Churn "<steps>"   players join, leave and come back in one match, step by step (rig\churn.ps1), with
#                      a whistle every 12 s or so (NHL_TEST_WHISTLE): a join takes seconds, not a minute.
#                      Example: -Copies 4 -Churn "join 3 H:LW, 4 A:RD; leave 1; join 1 A:C; kill 3; boot 3"
#   -MidJoinsOff       the host turns Allow Mid-Game Joining off on the create screen (with -Churn "refused 3 H:LW mid-game")
#   -Copies <n>        with -Churn: game copies (default 4; Player1 and Player2 start the match)
#   -SameSide          Player2 picks Player1's side (home) instead of the other
#   -Picks "<p1>,<p2>" the positions the two pick on side select (C, RW, LW, RD, LD, G; default C,C).
#                      Players pick any position and any team: a rig of two centres on the first two
#                      teams never saw a mid-match join mix up positions, builds, teams and name tags.
#   -ChangeTeams <n>   Player1 changes to the team n down the list from the default, Player2 n + 1 down;
#                      both take their team's next jersey
#   -ArcadeThrees      Create a Threes Arcade Drop-In and verify both clients receive the format.
#   -ThreeOnThree      Player1's session is EASHL 3 on 3 (NHL_TEST_SKATERS=3: Skaters 3, 8 players)
#   -InviteKeyCheck    (Team Play, implies -Tunnel) Player1 presses the left stick in the main
#                      menu, the room, side select and the loading screen: RinkSide's invite
#                      list must open at side select only ("[online] invite friends" in its
#                      log; B closes it). One verdict per screen, shots p_inv_*.png.
#   -PointerMenu       Two copies use pointer, keyboard and pad through team and jersey selection.
#   -CustomLobby       Two copies create and join a password-protected lobby. With -WatchAt they go on
#                      to a match in it (joins need the password "bbb": pass -JoinPassword bbb; a
#                      wrong password and none are refused, checked).
#   -FriendsOnly       with -JoinSeat: the match counts as an invite-only session once it starts
#                      (Blaze RINKSIDE_TEST_FRIENDS_ONLY=1); Player3 is Player1's friend, and a
#                      stranger's Join is refused (checked).
#   -SessionGrid       Three copies. Player2 browses a 5v5 and a 3v3 and joins the latter.
#   -FormatSwitch      Two copies exercise settings, host setup, reselecting sides and expanding.
#   -JoinerInvite      (Team Play, implies -Tunnel) a third copy (Player3, Player2's friend) waits in
#                      the main menu; once Player2 has JOINED Player1's session, Player2 invites
#                      Player3 from side select (left stick, A), Player3 accepts and must reach the
#                      same side select. The run ends there (no match).
#
# Each step waits for what the copies and the Blaze server log (title passed, signed in,
# in the room, session created and joined, game started and loaded, puck dropped),
# polled every 0.5 s. Up to the session join (and Team Play to the end) each menu is pressed as
# soon as the copy's front end says the screen takes input (NHL_APT_TRACE=1, on in every copy);
# Versus's Select Teams and Select Jerseys, and -ClassicMenu, keep fixed waits sized for the
# optimized build on an i7-8700K. Copies whose
# profiles are past the first-run prompts boot with NHL_FAST_BOOT=4 (-Env overrides both).
# <Out>\summary.txt has every step with its time and, at the end, PASS/FAIL per check. A screenshot
# per step lands in <Out>\shots\p<N>_*.png to check where each copy was
# (p<N>_99_stuck.png when a step timed out). A profile that has never run
# (out\online-local\p<N>\user empty) gets the first-run prompts first.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$GameRoot = "",
    [int]$Seconds = 60,
    [string]$Env = "",
    [string]$Lock = (& "$PSScriptRoot\rig\default_lock.ps1"),
    [int]$Budget = 570,
    [switch]$Versus,
    [switch]$Observer,
    [int]$ObserverJoinAt = -1,
    [int]$WatchAt = -1,
    [int]$PeriodMinutes = 0,
    [switch]$Tunnel,
    [switch]$ClassicMenu,
    [switch]$FullScreenMenu,
    [switch]$JoinerStick,
    [switch]$JoinerMenu,
    [switch]$JoinFromLobby,
    [switch]$RoomCount,
    [switch]$RoomReentry,
    [string]$RoomWays = "",
    [switch]$RoomFormed,
    [string]$ChooseSeat = "H:RW",
    [string]$JoinSeat = "",
    [string]$JoinPassword = "",
    [string]$JoinRefused = "",
    [string]$SecondJoiner = "",
    [switch]$RejoinAfterQuit,
    [switch]$SecondJoinLate,
    [switch]$LateFirstInput,
    [int]$SecondJoinDelay = 0,
    [int]$Player2QuitAt = -1,
    [switch]$ColdJoin,
    [switch]$ThreeOnThree,
    [switch]$ArcadeThrees,
    [switch]$JoinerStrategy,
    [int]$JoinerQuitAfter = -1,
    [switch]$SameSide,
    [string]$Picks = "C,C",
    [int]$ChangeTeams = 0,
    [switch]$Slots,
    [int]$SwitchAt = -1,
    [switch]$ToEnd,
    [switch]$Leave,
    [string]$Churn = "",
    [ValidateRange(3, 12)][int]$Copies = 4,
    [switch]$MidJoinsOff,
    [int]$PostGame = 0,
    [switch]$BlazeApi,
    [string]$Database = "",
    [switch]$PointerMenu,
    [switch]$CustomLobby,
    [switch]$FriendsOnly,
    [switch]$SessionGrid,
    [switch]$FormatSwitch,
    [switch]$InviteKeyCheck,
    [switch]$JoinerInvite,
    [switch]$ChatCheck,
    [int]$HandsOn = 0,
    [switch]$Shootout,
    [switch]$Direct,
    [switch]$PeerTunnel,
    [int]$DirectCut = -1,
    [switch]$Afk,
    [ValidateRange(20, 600)][int]$AfkSeconds = 30
)
if (-not $env:NHL_MUTE) { $env:NHL_MUTE = "1" }   # test copies stay silent (NHL_MUTE=0 to hear them)
$ErrorActionPreference = "Stop"
if ($RoomReentry) { $RoomCount = $true }
if ($InviteKeyCheck -or $JoinerInvite) { $Tunnel = $true }   # the invite list is a tunnel (online) feature
if ($ObserverJoinAt -ge 0) { $Observer = $true }
if ($SwitchAt -ge 0) { $Slots = $true }
if ($ChatCheck) {
    $ToEnd = $true
    # The relay's lag kick ends a Versus game early when one loaded copy falls behind on this PC
    # (run chat-check-1209-vs2: Player2 kicked after 31 s): the chat checks need the real end.
    $env:NHL_DEDICATED_LAGKICK = "0"
}
if ($LateFirstInput) {
    $env:NHL_DEDICATED_LAG = "127.0.0.3,delay=100,dir=up"
    $env:NHL_DEDICATED_TICKLOG = Join-Path (New-Item -ItemType Directory -Force $Out).FullName "ticklog"
    Remove-Item (Join-Path $env:NHL_DEDICATED_TICKLOG "tick-*.jsonl") -ErrorAction SilentlyContinue
} else { Remove-Item Env:NHL_DEDICATED_LAG, Env:NHL_DEDICATED_TICKLOG -ErrorAction SilentlyContinue }
# The switch without -ToEnd: -Seconds is the play after the switch.
if ($SwitchAt -ge 0 -and -not $ToEnd -and -not $PSBoundParameters.ContainsKey("Seconds")) { $Seconds = 20 }
if ($DirectCut -ge 0) { $Direct = $true }
if ($Direct) { $Versus = $true; $Tunnel = $true; $env:RINKSIDE_PEER_FAR_MS = "0" } else { Remove-Item Env:RINKSIDE_PEER_FAR_MS -ErrorAction SilentlyContinue }
if ($PeerTunnel) { $Versus = $true; $Tunnel = $true; $env:RINKSIDE_VERSUS_PEER = "1" } else { Remove-Item Env:RINKSIDE_VERSUS_PEER -ErrorAction SilentlyContinue }
if ($Afk) { $env:NHL_AFK_SECONDS = "$AfkSeconds" } else { Remove-Item Env:NHL_AFK_SECONDS -ErrorAction SilentlyContinue }
if ($Shootout) { $Versus = $true }   # the Versus flow, Online Shootout instead of Online Versus Play
$gated = -not ($Versus -or $ClassicMenu)
# Versus walks the same gated menus to its room: fixed presses lost one on the main menu and
# landed on Online Versus's quick match (run custom-debug-2026-11-27\relay-versus).
$gatedMenu = -not $ClassicMenu
$fullMenu = $gatedMenu -and ($FullScreenMenu -or $SessionGrid -or $PointerMenu -or $CustomLobby -or $FormatSwitch)
if ($Churn) { $WatchAt = 0 }
$watch = $WatchAt -ge 0
$copyList = if ($Churn) { 1..$Copies } elseif ($watch -and ($SecondJoiner -or $RejoinAfterQuit)) { 1, 2, 3, 4 } elseif ($watch -or $JoinerInvite -or $SessionGrid -or $RoomCount) { 1, 2, 3 } else { 1, 2 }
# The observer boots and walks its own menus (observer_walk.cpp) after P2 joins or at
# -ObserverJoinAt, then catches up: 60 s of play would end before it is live.
if (($Observer -or $watch) -and -not $PSBoundParameters.ContainsKey("Seconds")) { $Seconds = 180 }
if (($Observer -or $watch) -and -not $PSBoundParameters.ContainsKey("Budget")) { $Budget = 660 }
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$ol = Join-Path $repo "out\online-local"
if (-not $GameRoot) { $GameRoot = Join-Path (Split-Path (Join-Path $repo $Exe)) "game" }
$shots = Join-Path $Out "shots"
New-Item -ItemType Directory -Force $shots | Out-Null
$shots = (Resolve-Path $shots).Path   # .NET (window captures) resolves against its own current folder
. (Join-Path $PSScriptRoot "logscan.ps1")
. (Join-Path $PSScriptRoot "rig\churn.ps1")

$summary = Join-Path $Out "summary.txt"
function Say([string]$s) {
    $line = "[otp-match {0,4}s] {1}" -f [int]$clock.Elapsed.TotalSeconds, $s
    Write-Host $line
    # A reader watching the summary (tail, a monitor) can hold it for a moment: retry, never fail the run.
    for ($try = 1; $try -le 20; $try++) {
        try { Add-Content -Path $summary -Value $line -ErrorAction Stop; return } catch { Start-Sleep -Milliseconds 100 }
    }
}
# The first game's topology as Blaze set it: C# logs the game's NTOP, the Rust server one
# ServerGame line per game ("game N: Dedicated on host:port", "game N: peer hosted", "... no game
# server instance: peer hosted").
function GameTopology([string]$blazeLog) {
    $m = Select-String -Path $blazeLog -Pattern "mNetworkTopology\(NTOP\) = (CLIENT_SERVER_\w+)|\[ServerGame\]\[INFO\]: game \d+: (Dedicated on|peer hosted|.* peer hosted)" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $m) { return "" }
    if ($m.Matches[0].Groups[1].Success) { return $m.Matches[0].Groups[1].Value }
    if ($m.Matches[0].Groups[2].Value -eq "Dedicated on") { "CLIENT_SERVER_DEDICATED" } else { "CLIENT_SERVER_PEER_HOSTED" }
}
# A PASS/FAIL line for summary.txt's verdict block.
$verdicts = @()
function Verdict([string]$what, $pass, [string]$detail = "") {
    $script:verdicts += "{0} {1}{2}" -f $(if ([bool]$pass) { "PASS" } else { "FAIL" }), $what, $(if ($detail) { ": $detail" } else { "" })
}
function Send([int]$n, [string[]]$lines) {
    $pad = Join-Path $ol "p$n\pad.txt"
    for ($try = 1; ; $try++) {   # the game empties the file while it runs, so it can be locked briefly
        # (an IOException, or "Stream was not readable" when the game holds it mid-rewrite)
        # Append-only (Add-Content also reads the file for its encoding, which the game's hold refused
        # for over 6 s in run r63).
        try {
            $bytes = [Text.Encoding]::ASCII.GetBytes(($lines -join "`r`n") + "`r`n")
            $fs = [IO.File]::Open($pad, "Append", "Write", "ReadWrite, Delete")
            try { $fs.Write($bytes, 0, $bytes.Length) } finally { $fs.Dispose() }
            return
        }
        catch { if ($try -ge 60) { throw }; Start-Sleep -Milliseconds 100 }   # up to 6 s (run direct-2: 2 s was not enough)
    }
}
function Both([string[]]$lines) { Send 1 $lines; Send 2 $lines }
# Play moves go to a copy one step at a time (Feed), not as one 8 s chunk: the pad takes its whole
# file at once, so a chunk queued as an intermission opened kept skating its stick and pressing A
# in the pause menu, down to Quit and Yes (run r09: the match ended after the first period). While
# a copy's online overlay is up (intermission or shared pause, which end by themselves) its queue
# waits.
$script:feedQ = @{}; $script:feedAt = @{}; $script:ovlFrom = @{}; $script:ovlUp = @{}; $script:feedHeld = @{}
function OverlayUp([int]$n) {
    $size = LogSize $n
    if (-not $ovlFrom.ContainsKey($n) -or $size -lt $ovlFrom[$n]) { $script:ovlFrom[$n] = 0 }   # new or rotated log
    $text = LogFrom $n $ovlFrom[$n]
    $script:ovlFrom[$n] = $size
    $m = [regex]::Matches($text, "Handle_OnlineOverlay :: sAction = (SHOW|HIDE)")
    if ($m.Count) { $script:ovlUp[$n] = $m[$m.Count - 1].Groups[1].Value -eq "SHOW" }
    $ovlUp[$n] -eq $true
}
function StepMs([string]$step) {
    $w = $step -split " "
    if ($w[0] -eq "wait") { return [int]$w[1] }
    if ($w[0] -match "^[LR][XY]$") { return [int]$w[2] }
    if ($w[0] -eq "shot") { return 0 }
    200
}
function Feed([int]$n) {
    if (OverlayUp $n) {
        if (-not $feedHeld[$n]) { Say "Player$n is in an intermission or shared pause: its moves wait" }
        $script:feedHeld[$n] = $true; return
    }
    $script:feedHeld[$n] = $false
    if (-not $feedQ[$n].Count -or $clock.Elapsed.TotalMilliseconds -lt $feedAt[$n]) { return }
    $step = $feedQ[$n][0]; $script:feedQ[$n] = @($feedQ[$n] | Select-Object -Skip 1)
    if ($step -notlike "wait *") { Send $n @($step) }
    $script:feedAt[$n] = $clock.Elapsed.TotalMilliseconds + (StepMs $step)
}
function Shot([string]$name) { Both @("shot $name") }
# Draw calls per frame from [nhl-vk-fps]: title ~63, menus ~90-180, on the ice 1000+.
function Draws([int]$n) {
    $m = LogMatch (Join-Path $ol "p$n\nhllegacy_p$n.log") "draws/frame=(\d+)" -Last
    if ($m) { [int]$m.Groups[1].Value } else { 0 }
}
function Check { if ($clock.Elapsed.TotalSeconds -ge $Budget) { throw "over the $Budget s budget" } }
# -InviteKeyCheck: Player1 taps the left stick on screen $where; the invite list must open
# there ($open) or not. An open list is closed with B.
function InviteKey([string]$where, [bool]$open) {
    if (-not $InviteKeyCheck) { return }
    $from = LogSize 1
    Send 1 @("LS 300", "wait 1500", "shot p_inv_$where")
    $end = $clock.Elapsed.TotalSeconds + 3
    while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom 1 $from) -notmatch "\[online\] invite friends") { Start-Sleep -Milliseconds 100 }
    $opened = (LogFrom 1 $from) -match "\[online\] invite friends"
    Say "invite key at $($where): list $(if ($opened) { 'opened' } else { 'stayed shut' })"
    Verdict "invite list on the left stick at $where" ($opened -eq $open) $(if ($open) { "expected to open" } else { "expected to stay shut" })
    if ($opened) { Send 1 @("wait 1800", "B", "wait 800"); Pause 3 }
}

# The observer (-Observer): mint it for Player1's game, then start copy 3 with C4's env (and the
# -Env already in this session). Its relay is reached on loopback: the answer names the
# provider's public address, which this PC may not reach itself.
$obsKey = -join (1..32 | ForEach-Object { "{0:x}" -f (Get-Random -Maximum 16) })
$obsDelay = 0
function StartObserver {
    $answer = $null
    for ($try = 1; -not $answer; $try++) {
        try {
            $answer = Invoke-RestMethod "http://127.0.0.1:8082/nhl14/observers" -Method Post -TimeoutSec 10 `
                -Headers @{ "X-Observer-Key" = $obsKey } -ContentType "application/json" -Body '{"player":"Player1"}'
        } catch { if ($try -ge 3) { throw "observer mint failed: $_" }; Pause 3 }
    }
    $script:obsDelay = [int]$answer.delay
    Say "observer $($answer.name) minted: game $($answer.gameId), $($answer.mode), $($answer.delay) s behind"
    $dir = Join-Path $ol "p3"
    New-Item -ItemType Directory -Force (Join-Path $dir "user"), (Join-Path $dir "cache") | Out-Null
    $env:NHL_ONLINE_IP = "127.0.0.4"
    $env:NHL_PROFILE_NAME = $answer.name
    $env:NHL_ONLINE_TICKET = ""
    $env:NHL_ACCOUNT_TOKEN = ""
    $env:NHL_OBSERVER = "1"
    $env:NHL_OBSERVER_TOKEN = $answer.token
    $env:NHL_OBSERVER_STREAM = "127.0.0.1:" + ($answer.relay -split ":")[-1]
    $env:NHL_OBSERVER_MODE = $answer.mode
    # It walks its own menus through this file; the script adds only screenshots.
    $env:NHL_DEV_PAD = Join-Path $dir "pad.txt"
    Set-Content -Encoding ascii $env:NHL_DEV_PAD ""
    Start-Process -FilePath (Join-Path $repo $Exe) -WorkingDirectory $dir -ArgumentList @(
        "--game_data_root", "`"$GameRoot`"",
        "--user_data_root", "`"$(Join-Path $dir 'user')`"",
        "--cache_root", "`"$(Join-Path $dir 'cache')`"",
        "--log_file", "`"$(Join-Path $dir 'nhllegacy_p3.log')`""
    ) | Out-Null
    foreach ($k in "NHL_OBSERVER", "NHL_OBSERVER_TOKEN", "NHL_OBSERVER_STREAM", "NHL_OBSERVER_MODE", "NHL_DEV_PAD") { Remove-Item "Env:$k" }
    $script:obsStarted = $true
    $script:obsShotAt = $clock.Elapsed.TotalSeconds
}
# The observer's screen every 15 s from its start.
function ObserverShot {
    if (-not $obsStarted -or $clock.Elapsed.TotalSeconds - $obsShotAt -lt 15) { return }
    $script:obsShotAt = $clock.Elapsed.TotalSeconds
    Send 3 @("shot p3_obs_$([int]$clock.Elapsed.TotalSeconds)")
}
$obsStarted = $false
$joinAnswer = ""
$joinAnswer4 = ""
$probeWrong = ""; $probeNone = ""
$rejoinSent = $false; $rejoinPolled = -99; $reopenedAt = -1; $lateSent = $false
$reoffered = @{ 3 = $false; 4 = $false }
$stratSent = $false
$joinNoticeShot = $false
$duringNext = 0
$joinStartAt = -1
$playsAt = -1
$firstPlaysAt = -1
$player2Quit = $false
$quitDone = $false
$stickSent = $false
$jmSent = $false
$liveAt = -1
$pmSent = $false
# -WatchAt: once signed in (it may be late, after the first-run prompts), Player3 goes past the
# welcome message and idles in the main menu, where the game takes an accepted invite.
$p3MenuAt = -1
$p4MenuAt = -1
function P3ToMenu {
    if (($SecondJoiner -or $RejoinAfterQuit) -and $p4MenuAt -lt 0 -and (Blaze "Player4: logged in")) {
        Send 4 @("wait 8000", "shot p_04_main")
        $script:p4MenuAt = $clock.Elapsed.TotalSeconds
    }
    if (-not $watch -or $p3MenuAt -ge 0 -or -not (Blaze "Player3: logged in")) { return }
    Send 3 @("wait 8000", "shot p_03_main")
    $script:p3MenuAt = $clock.Elapsed.TotalSeconds
}
# POST /api/join as the launcher's or the F1 menu's Join does: "ok <status>" or "refused <body>".
function JoinAs([string]$name, [string]$game, [string]$seat, [string]$password = $JoinPassword, [switch]$Watch) {
    $api = "http://127.0.0.1:8470/api"
    try { Invoke-RestMethod "$api/register" -Method Post -ContentType "application/json" -TimeoutSec 10 -Body (@{ username = $name; password = "online-test" } | ConvertTo-Json) | Out-Null } catch { }
    $token = (Invoke-RestMethod "$api/login" -Method Post -ContentType "application/json" -TimeoutSec 10 `
        -Body (@{ username = $name; password = "online-test" } | ConvertTo-Json)).token
    $body = @{ gameId = $game; seat = $(if ($seat -eq "any") { "" } else { $seat }) }
    if ($Watch) { $body.Remove("seat") }
    if ($password) { $body.password = $password }
    try {
        $answer = Invoke-RestMethod "$api/$(if ($Watch) { "spectate" } else { "join" })" -Method Post -ContentType "application/json" -TimeoutSec 15 `
            -Headers @{ Authorization = "Bearer $token" } -Body ($body | ConvertTo-Json)
        return "ok $($answer.status)"
    } catch {
        return "refused $($_.ErrorDetails.Message)"
    }
}
# -SecondJoiner: the joiner whose position went to the other gets the chooser; it takes the first open one.
# -JoinSeat any: the chooser opens for the one joiner too (run r22: nobody confirmed it).
function Reoffer {
    foreach ($n in 3, 4) {
        if (($SecondJoiner -or $JoinSeat -eq "any") -and -not $reoffered[$n] -and (Has (Join-Path $ol "p$n/nhllegacy_p$n.log") "\[seat\] (the position asked for went to someone else|joined from the lobby list: choosing)")) {
            $script:reoffered[$n] = $true
            Send $n @("wait 1500", "shot p$($n)_reoffer", "A", "wait 1500", "shot p$($n)_reoffer_asked")
            Say "Player$n lost its position to the other joiner: takes the chooser's first open one"
        }
    }
}
# -JoinerQuitAfter: Player3's game is killed that long after it plays.
function JoinerQuit {
    if ($JoinerQuitAfter -ge 0 -and $playsAt -lt 0 -and (Blaze "Observer \[?@Player3.* plays in slot")) { $script:playsAt = $clock.Elapsed.TotalSeconds }
    if ($JoinerQuitAfter -ge 0 -and $playsAt -ge 0 -and -not $quitDone -and
        $clock.Elapsed.TotalSeconds - $playsAt -ge $JoinerQuitAfter) {
        Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" |
            Where-Object { $_.CommandLine -like "*nhllegacy_p3.log*" } |
            ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
        $script:quitDone = $true
        Say "Player3's game killed mid-match ($JoinerQuitAfter s after it played)"
    }
    if ($SecondJoinLate -and $firstPlaysAt -lt 0 -and (Blaze "Observer \[?@Player3.* plays in slot")) { $script:firstPlaysAt = $clock.Elapsed.TotalSeconds }
    if ($SecondJoinLate -and -not $lateSent -and $firstPlaysAt -ge 0 -and $clock.Elapsed.TotalSeconds - $firstPlaysAt -ge $SecondJoinDelay) {
        $game = (LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "game (\d+): play started").Groups[1].Value
        $script:joinAnswer4 = JoinAs "Player4" $game $SecondJoiner
        $script:lateSent = $true
        Say "Player3 plays: Player4 pressed Join ($SecondJoiner) on game $game ($joinAnswer4)"
    }
    # -RejoinAfterQuit: the lobby list shows the seat open again, then Player4 takes it.
    if ($RejoinAfterQuit -and $quitDone -and -not $rejoinSent -and $clock.Elapsed.TotalSeconds - $rejoinPolled -ge 3) {
        $script:rejoinPolled = $clock.Elapsed.TotalSeconds
        $game = (LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "game (\d+): play started").Groups[1].Value
        try { $list = Invoke-RestMethod "http://127.0.0.1:8470/api/lobbies" -TimeoutSec 5 } catch { return }
        $g = @($list.games | Where-Object { "$($_.id)" -eq $game }) | Select-Object -First 1
        if ($g -and @($g.join.open) -contains $JoinSeat) {
            $script:reopenedAt = $clock.Elapsed.TotalSeconds
            $script:joinAnswer4 = JoinAs "Player4" $game $JoinSeat
            $script:rejoinSent = $true
            Say "the lobby list shows $JoinSeat open again: Player4 pressed Join ($joinAnswer4)"
        }
    }
}
# -Player2QuitAt: one of the two who started the match is killed that long into play, so whoever
# joins later starts from a checkpoint without them.
function Player2Quit {
    if ($Player2QuitAt -lt 0 -or $player2Quit -or $clock.Elapsed.TotalSeconds - $playStart -lt $Player2QuitAt) { return }
    Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*nhllegacy_p2.log*" } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    $script:player2Quit = $true
    Say "Player2's game killed mid-match"
}
# The joiners playing now (-ToEnd sends them the players' moves, intermission A presses included).
function JoinersPlaying {
    @(3, 4 | Where-Object { $copyList -contains $_ -and -not ($_ -eq 3 -and $quitDone) -and (Blaze "Observer \[?@Player$_.* plays in slot") })
}
# Then it presses Watch on the website (the match server's POST /api/spectate).
function Watch {
    $game = (LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "game (\d+): play started").Groups[1].Value
    $api = "http://127.0.0.1:8470/api"
    $token = (Invoke-RestMethod "$api/login" -Method Post -ContentType "application/json" -TimeoutSec 10 `
        -Body (@{ username = "Player3"; password = "online-test" } | ConvertTo-Json)).token
    if ($JoinSeat) {
        if ($JoinPassword) {
            # A private game: someone with a wrong password, or none, is turned away (no game of theirs runs).
            $script:probeWrong = JoinAs "Stranger1" $game $JoinSeat "not-$JoinPassword"
            $script:probeNone = JoinAs "Stranger2" $game $JoinSeat " "
            Say "a wrong password: $probeWrong; no password: $probeNone"
        }
        if ($FriendsOnly) {
            $script:probeWrong = JoinAs "Stranger1" $game $JoinSeat
            Say "a stranger: $probeWrong"
        }
        if ($ColdJoin) {
            Get-CimInstance Win32_Process -Filter "Name = 'nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*nhllegacy_p3.log*" } |
                ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
            Pause 2
            Say "Player3's game closed"
        }
        $script:joinAnswer = JoinAs "Player3" $game $JoinSeat
        Say "Player3 pressed Join ($JoinSeat) on game $game ($joinAnswer)"
        if ($ColdJoin) {
            # The launcher then starts the game; the request waits for it (SPECTATE_TTL).
            & (Join-Path $PSScriptRoot "online_local.ps1") -GameRoot $GameRoot -Exe $Exe -Count 3 -Only 3 -DevPad -Accounts ",,$token" | Out-Null
            Say "Player3's game started"
        }
        if ($SecondJoiner -and -not $SecondJoinLate) {
            $script:joinAnswer4 = JoinAs "Player4" $game $SecondJoiner
            Say "Player4 pressed Join ($SecondJoiner) on game $game ($joinAnswer4)"
        }
    } else {
        $answer = Invoke-RestMethod "$api/spectate" -Method Post -ContentType "application/json" -TimeoutSec 10 `
            -Headers @{ Authorization = "Bearer $token" } -Body (@{ gameId = $game } | ConvertTo-Json)
        Say "Player3 pressed Watch on game $game ($($answer.status))"
    }
    $script:obsStarted = $true
    $script:obsShotAt = $clock.Elapsed.TotalSeconds
}
function Pause([double]$s) { Check; Start-Sleep -Milliseconds ([int]($s * 1000)) }
# The Blaze server's log says when each copy signs in, joins the room, creates or joins
# the session, and when the game loads and the puck drops.
function Has([string]$path, [string]$pattern) { [bool](LogMatch $path $pattern) }
function Blaze([string]$pattern) { Has (Join-Path $repo "out\online-test\blaze\blaze.log") $pattern }
function Marked([int]$n, [string]$text) { Has (Join-Path $ol "p$n\nhllegacy_p$n.log") "\[dev-pad\] mark $text" }
# Polls $cond every 0.5 s; after $max seconds takes a screenshot and fails the run.
function Until([string]$what, [int]$max, [scriptblock]$cond) {
    $end = $clock.Elapsed.TotalSeconds + $max
    while (-not (& $cond)) {
        if ($clock.Elapsed.TotalSeconds -ge $end) { Shot "p_99_stuck"; Pause 2; throw "no $what after $max s" }
        Pause 0.5
    }
    Say $what
}
# Copy n's log from byte $from on (the game keeps writing it; "" while it can't be read).
function LogOf([int]$n) { Join-Path $ol "p$n\nhllegacy_p$n.log" }
# A log goes on in a new file every 5 MB (.1 the one before, .2 before that): read as one, or a long match's later
# lines sit before the place the last look ended (run ch3 2026-12-21: a hand-over went unseen).
function LogParts([int]$n) {
    $log = LogOf $n
    @(foreach ($k in 9..1) { $log -replace "\.log$", ".$k.log" }) + $log | Where-Object { Test-Path $_ }
}
function LogSize([int]$n) { $size = 0L; foreach ($f in LogParts $n) { try { $size += (Get-Item $f -ErrorAction Stop).Length } catch { } }; $size }
function LogFrom([int]$n, [long]$from) {
    $text = ""
    foreach ($f in LogParts $n) {
        try {
            $fs = [IO.File]::Open($f, "Open", "Read", "ReadWrite, Delete")
            try {
                if ($from -lt $fs.Length) { $null = $fs.Seek($from, "Begin"); $text += (New-Object IO.StreamReader $fs).ReadToEnd(); $from = 0 }
                else { $from -= $fs.Length }
            } finally { $fs.Dispose() }
        } catch { }
    }
    $text
}
# Sends $press to copies $who, then waits until each one's log after its press matches $until:
# the front end's trace (NHL_APT_TRACE) names a screen's file as it opens and logs
# "onAnimateInComplete" when it takes input, "Flow menu change: true" for a menu.
function Go([string]$what, [int[]]$who, [string[]]$press, [string]$until, [int]$max = 30) {
    $from = @{}
    foreach ($n in $who) { $from[$n] = LogSize $n; Send $n $press }
    Until $what $max { @($who | Where-Object { (LogFrom $_ $from[$_]) -notmatch $until }).Count -eq 0 }
}

# -SwitchAt: what tools/deploy/blaze_deploy.sh does on a server. Slot b starts and is healthy (its
# presence reached the match server), new sign-ins go to it, slot a drains.
$test = Join-Path $repo "out\online-test"
function MatchSlots {
    try {
        (Invoke-RestMethod "http://127.0.0.1:8470/api/server/tunnel" -Method Post -TimeoutSec 5 -ContentType "application/json" `
            -Headers @{ "X-Server-Key" = "online-test-key" } -Body '{"op":"presence"}').presence
    } catch { $null }
}
# The stand-in game: holds a game on slot a until the release file appears.
$client = Join-Path $test "slotclient"
$release = Join-Path $test "holder-release"
function StartHolder {
    $csc = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\Roslyn\csc.exe"
    $bin = Join-Path $repo "online\blazeserver\bin\Debug\net8.0"
    $runtime = (& dotnet --list-runtimes | Where-Object { $_ -match '^Microsoft.NETCore.App 8\.' } | Select-Object -Last 1)
    $null = $runtime -match '^Microsoft.NETCore.App (\S+) \[(.+)\]$'
    New-Item -ItemType Directory -Force $client | Out-Null
    Copy-Item (Join-Path $bin '*.dll') $client
    $refs = @(Get-ChildItem (Join-Path $Matches[2] $Matches[1]) -Filter '*.dll' | Where-Object { $_.Name -match '^(System|Microsoft|netstandard|mscorlib)' -and $_.Name -notmatch 'Native' } | ForEach-Object { '/r:' + $_.FullName }) +
            @(Get-ChildItem $client -Filter '*.dll' | ForEach-Object { '/r:' + $_.FullName })
    & $csc /nologo /noconfig /nostdlib /langversion:latest /nullable:disable /target:exe /nowarn:1701 "/out:$client\slotclient.dll" @refs (Join-Path $repo "tools\tests\test_slot_client.cs") | Out-Null
    '{"runtimeOptions":{"tfm":"net8.0","framework":{"name":"Microsoft.NETCore.App","version":"8.0.0"}}}' | Set-Content (Join-Path $client 'slotclient.runtimeconfig.json')
    Remove-Item $release -ErrorAction SilentlyContinue
    $script:holder = Start-Process dotnet -ArgumentList "`"$client\slotclient.dll`"", 'session', '127.0.0.1', '16767', 'Holder1', '9001', 'create', "hold:`"$release`"" `
        -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $test "holder.log")
    Until "the stand-in game on slot a" 30 { Has (Join-Path $test "holder.log") "create ok" }
}
$holder = $null
# What a copy's window shows, the host's overlay (corner notice, chat) included: the pad's "shot"
# has only the game's own picture.
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class RsWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, int w, int l);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[RsWin]::SetProcessDPIAware() | Out-Null
# Exercise the ImGui window input path on this rig copy without moving the system cursor.
function LobbyInput([int]$n, [int]$x, [int]$y, [string]$typed = "", [int]$virtualKey = 0) {
    $p = Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*online-local\p$n\user*" } | Select-Object -First 1
    $h = (Get-Process -Id $p.ProcessId).MainWindowHandle
    $r = New-Object RsWin+RECT
    if (!$h -or ![RsWin]::GetClientRect($h, [ref]$r)) { throw "missing lobby window" }
    if ($virtualKey) {
        [void][RsWin]::PostMessage($h,0x100,$virtualKey,1)
        Pause 0.15
        [void][RsWin]::PostMessage($h,0x101,$virtualKey,1)
    } elseif ($typed) {
        foreach ($ch in $typed.ToCharArray()) { [void][RsWin]::PostMessage($h,0x102,[int]$ch,1) }
    } else {
        $pos = ([int]($x*$r.R/1280)) -bor ([int]($y*$r.B/720) -shl 16)
        [void][RsWin]::PostMessage($h,0x200,0,$pos)
        Pause 0.12
        [void][RsWin]::PostMessage($h,0x201,1,$pos)
        Pause 0.15
        [void][RsWin]::PostMessage($h,0x202,0,$pos)
    }
    Pause 0.4
}
function WindowShot([int]$n, [string]$name) {
    $p = Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*online-local\p$n\user*" } | Select-Object -First 1
    if (-not $p) { return }
    $h = (Get-Process -Id $p.ProcessId).MainWindowHandle
    $r = New-Object RsWin+RECT
    if ($h -eq 0 -or -not [RsWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc()
    [RsWin]::PrintWindow($h, $dc, 3) | Out-Null   # client area, full content (Vulkan/DirectX)
    $g.ReleaseHdc($dc); $g.Dispose()
    # A capture is evidence, never a verdict: one that can't be saved must not end the run.
    try { $bmp.Save((Join-Path $shots "p$($n)_win_$name.png")) } catch { Say "window shot p$($n)_win_$name not saved: $($_.Exception.Message)" }
    finally { $bmp.Dispose() }
}
# -ChatCheck (online/client/social/chat.h): the global room is closed from the loading screen until the match is
# over, the game room carries lines in play and on the post-game screens, and a player who leaves
# the game is cleared and gets nothing more.
$script:chatPlayFrom = -1
# Copy n's [chat] lines so far, oldest first. The game rotates its log at 5 MB (nhllegacy_pN.1.log,
# .2.log) and a whole match fills it, so byte offsets don't last: these checks count lines instead.
function ChatLog([int]$n) {
    $d = Join-Path $ol "p$n"
    $text = foreach ($f in "nhllegacy_p$n.2.log", "nhllegacy_p$n.1.log", "nhllegacy_p$n.log") {
        try {
            $fs = [IO.File]::Open((Join-Path $d $f), "Open", "Read", "ReadWrite, Delete")
            try { (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() }
        } catch { "" }
    }
    @(($text -join "`n") -split "`n" | Where-Object { $_.Contains("[chat]") })
}
function ChatCount([int]$n, [string]$pattern) { @(ChatLog $n | Where-Object { $_ -match $pattern }).Count }
# The copy's global room is closed: its last "[chat] match on" comes after its last "match over".
function ChatInMatch([int]$n) {
    $log = (ChatLog $n) -join "`n"
    $on = $log.LastIndexOf("[chat] match on"); $over = $log.LastIndexOf("[chat] match over")
    $on -ge 0 -and $on -gt $over
}
function ChatInPlay {
    foreach ($n in 1, 2) { Verdict "Player$n global chat room closed in play" (ChatInMatch $n) }
    $script:chatPlayFrom = ChatCount 2 "\[chat\] line from"
    Send 1 @("say chat check in play")
}
function ChatAfterMatch {
    if ($chatPlayFrom -ge 0) {
        Verdict "game chat in play: Player2 got Player1's line" ((ChatCount 2 "\[chat\] line from") -gt $chatPlayFrom)
        Verdict "Player1 sent nothing to the global room in play" ((ChatCount 1 "global line queued") -eq 0)
    }
    try { Until "both copies' global chat room open again (match over)" 120 { -not (ChatInMatch 1) -and -not (ChatInMatch 2) } }
    catch { }
    foreach ($n in 1, 2) {
        $why = [regex]::Matches(((ChatLog $n) -join "`n"), "\[chat\] match over \(([^)]*)\)") | Select-Object -Last 1
        Verdict "Player$n global chat room open after the match" (-not (ChatInMatch $n)) $(if ($why) { $why.Groups[1].Value })
    }
    $from = @{ 1 = (ChatCount 1 "\[chat\] line from"); 2 = (ChatCount 2 "\[chat\] line from") }
    Send 1 @("say chat check post-game")
    Send 2 @("say chat check post-game reply")
    $got = @{ 1 = $false; 2 = $false }
    for ($i = 0; $i -lt 40 -and -not ($got[1] -and $got[2]); $i++) {
        foreach ($n in 1, 2) { if ((ChatCount $n "\[chat\] line from") -gt $from[$n]) { $got[$n] = $true } }
        Pause 0.5
    }
    Verdict "post-game chat: Player2 got Player1's line" $got[2]
    Verdict "post-game chat: Player1 got Player2's line" $got[1]
    foreach ($n in 1, 2) { WindowShot $n "chat_postgame" }
    # Player2 leaves the post-game screens (A, as the observer walk does) until its game is gone.
    $offBefore = ChatCount 2 "no game: chat off|post-game room closed"
    $left = $false
    # An online shootout ends on its menu (Resume Shootout, Instant Replay, Help, Settings, Exit:
    # A only opens the replay, run chat-check-1209-so3): Exit, 3 down, and Yes on its prompt.
    $leave = if ($Shootout) { @("B", "wait 1500", "DOWN", "wait 600", "DOWN", "wait 600", "DOWN", "wait 600",
                                "shot p2_11_exit", "A", "wait 2500", "shot p2_12_confirm", "UP", "wait 600", "A") }
             else { @("A") }
    for ($i = 0; $i -lt 15 -and -not $left; $i++) {
        Send 2 $leave
        for ($j = 0; $j -lt $(if ($Shootout) { 24 } else { 8 }) -and -not $left; $j++) { Pause 0.5; $left = (ChatCount 2 "no game: chat off|post-game room closed") -gt $offBefore }
    }
    Verdict "Player2 left the game: its game chat closed and cleared" $left
    if ($left) {
        $from2 = ChatCount 2 "\[chat\] line from"
        Send 1 @("say chat check after Player2 left")
        Pause 8
        Verdict "Player2 got nothing from the game it left" ((ChatCount 2 "\[chat\] line from") -eq $from2)
        foreach ($n in 1, 2) { WindowShot $n "chat_after_leave" }
    }
}
# Slot b starts while the copies boot and the stand-in while the match loads (the copies only
# wait then), so the switch itself is just the redirect and the drain. (A stand-in started
# earlier would be first in Player2's game list.)
function PrepareSlots {
    StartHolder
    Until "slot b up" 90 { Has (Join-Path $test "blaze-b\blaze.log") "Zamboni3 rolling started" }
    Until "slot b's presence at the match server" 30 { $p = MatchSlots; $p -and $p.b -and $p.b.age -lt 10 }
}
function SwitchSlots {
    Set-Content -Encoding ascii (Join-Path $test "active-slot") "16768"
    New-Item -ItemType File (Join-Path $test "blaze\drain") -Force | Out-Null
    Until "slot a draining" 10 { Blaze "drain: started" }
    $script:switched = $clock.Elapsed.TotalSeconds
}
$switched = -1
# In a match the update notice shows in the scorebug's own drop-down message for 15 s once it
# changes (online/client/spectating/spectate_ui_assets.inc), and the game logs [native-notice]: capture it as it comes.
$noticeShot = @{}
function NoticeShots {
    foreach ($n in 1, 2) {
        if ($switched -ge 0 -and -not $noticeShot[$n] -and (Has (LogOf $n) "\[native-notice\] .*restart RinkSide")) {
            Start-Sleep -Seconds 2; WindowShot $n "notice"; $noticeShot[$n] = $true
            Say "Player$n's scorebug notice: update ready"
        }
    }
}
# Wait for the automatic sign-in handoff. A manual Continue here would open Play.
function WaitMainMenu([int[]]$who) {
    Until "main menu after sign-in" 45 {
        @($who | Where-Object { (LogFrom $_ 0) -notmatch "WelcomeBackScreen::_OnContinue[\s\S]*Flow menu change: true" }).Count -eq 0
    }
}
function ToRoom([int[]]$who) {
    $start = @{}
    foreach ($n in $who) { $start[$n] = LogSize $n }
    Go "direct room list" $who @("wait 1200", "Y") "\[asset-open\] \S*\\roomlistscreen\.big[\s\S]*onAnimateInComplete" 20
    foreach ($n in $who) {
        $route = ((LogFrom $n $start[$n]) -split 'roomlistscreen\.big',2)[0]
        # Under load one Y can log two key-downs ~30 ms apart (runs r41-r43): fine while the
        # room list opened once.
        $keys = [regex]::Matches($route, 'onKeyDown\(\)').Count
        if ($keys -lt 1 -or $keys -gt 2 -or [regex]::Matches($route, 'gLoadRoomListCb').Count -ne 1) {
            throw "Player$n did not open Lobby with a single Y event"
        }
    }
    Press $who "DOWN" "RoomListScreen\] localEventHandler_Navigating: keyCode = 40,"
    if ($SessionGrid) { Pause 0.5; WindowShot 2 "lobbies" }
    # Versus Lobby is the first room: back up (the DOWN proved the list takes input).
    if ($Versus) { Press $who "UP" "RoomListScreen\] localEventHandler_Navigating: keyCode = 38," }
    Go "in the room" $who @("shot p_04_rooms", "A") "\[asset-open\] \S*\\lobby\\room\.big[\s\S]*onAnimateInComplete"
}
# Player3 goes in and out of the room (-RoomReentry), one -RoomWays entry each.
function ReenterRoom([int]$entered) {
    # Ways in: "menu" (out to the main menu, Lobby again), "list" (back one screen, A on the
    # same row), "double" (as "list", A pressed twice).
    $first = $entered; $i = 0
    $ways = if ($RoomWays) { $RoomWays -split "," } else { "menu", "list", "double 300", "menu double 100", "menu double 300", "menu double 500", "list", "menu" }
    foreach ($way in $ways) {
        $i++
        $joins = @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player3: joinRoom").Count
        Pause 2
        $from = LogSize 3
        if ($way -like "first*") {
            # From the main menu, where Player3 has waited: Lobby, then A (twice, <N> ms apart).
            Send 3 (@("Y", "wait 2500", "DOWN", "wait 600", "A 80") + $(if ($way -match "(\d+)") { @("wait $($Matches[1])", "A 80") }))
            Pause 9
        } elseif ($way -eq "menu") {
            Send 3 @("B", "wait 3000", "B", "wait 3000")
            Pause 7
            try { ToRoom 3 } catch { Say "$_" }
        } elseif ($way -like "menu double*") {
            Send 3 @("B", "wait 3000", "B", "wait 3000", "Y", "wait 2500", "A 80", "wait $($way.Split(' ')[2])", "A 80")
            Pause 15
        } else {
            Send 3 (@("B", "wait 2500", "A 80") + $(if ($way -like "double*") { @("wait $($way.Split(' ')[1])", "A 80") }))
            Pause 7
        }
        Send 3 @("shot p_re_$i")
        WindowShot 3 "reentry_$i"
        $in = @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player3: joinRoom").Count -gt $joins
        $popup = (LogFrom 3 $from) -match "Flow popup change: true|showBasic"
        Say "way $i ($way): entered $in, popup $popup"
        if ($in -and -not $popup) { $entered++ }
        if ($popup) { Send 3 @("A", "wait 1000") }
    }
    Verdict "Player3 entered the room every time" ($entered -eq $ways.Count + $first) "$entered of $($ways.Count + $first)"
}
# Steers Player $n's position chooser to $seat ("H:RW") by its "[seat] choosing <seat>" lines: LEFT /
# RIGHT to the away / home team, DOWN through that team's open positions; then a shot ($tag) and A.
# True when it reached $seat (else A takes whatever is chosen).
function PickSeat([int]$n, [string]$seat, [string]$tag) {
    $now = ""
    for ($k = 0; $k -lt 14; $k++) {
        $all = [regex]::Matches((LogFrom $n 0), "\[seat\] choosing (\S+)")
        $seen = $all.Count
        $now = if ($seen) { $all[$seen - 1].Groups[1].Value } else { "" }
        if ($now -eq $seat) { break }
        if (-not $now) { Pause 0.5; continue }   # not open yet
        $key = if ($now[0] -ne $seat[0]) { if ($seat[0] -eq "A") { "LEFT" } else { "RIGHT" } } else { "DOWN" }
        Send $n @($key)
        # The copy's line can come 1.5 s after the press on a busy PC (run r56: a second press
        # then stepped past the seat): wait longer, and settle before reading again.
        $end = $clock.Elapsed.TotalSeconds + 4
        while ($clock.Elapsed.TotalSeconds -lt $end -and [regex]::Matches((LogFrom $n 0), "\[seat\] choosing ").Count -eq $seen) { Start-Sleep -Milliseconds 100 }
        Pause 0.5
    }
    Pause 1
    WindowShot $n "${tag}_chooser"   # the chooser is RinkSide's overlay: only a window capture has it
    Send $n @("shot ${tag}_seat", "A")
    return $now -eq $seat
}
# Presses $button on each copy until its log shows $handled (a press can come too early and be
# dropped), so a dropped press is retried instead of shifting every later one.
function Press([int[]]$who, [string]$button, [string]$handled) {
    foreach ($n in $who) {
        for ($try = 1; ; $try++) {
            $from = LogSize $n
            Send $n @($button)
            $end = $clock.Elapsed.TotalSeconds + 0.8
            while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $from) -notmatch $handled) { Start-Sleep -Milliseconds 100 }
            if ((LogFrom $n $from) -match $handled) { break }
            if ($try -ge 10) { Shot "p_99_stuck"; Pause 2; throw "Player$n never took $button" }
        }
    }
}
# Both players leave the match from the pause menu.
function LeaveMatch {
    # The online pause menu: Resume Game, Exit; Exit asks "quit the current game?" (Yes, No: No highlighted).
    # The menu drops a press for a moment after it shows (nothing logs when one is taken): a
    # dropped DOWN makes the A resume the game, so then open it again.
    # A stoppage (whistle, replay) as a player pauses makes it the game's shared pause instead:
    # both copies get the full pause screen with a 30 s countdown (Handle_OnlineOverlay SHOW
    # "1|..."), which ends by itself (HIDE), and the online pause menu never opens (run
    # native-2). Then wait that pause out, at most 45 s, and leave again; a second one fails.
    $shared = "Handle_OnlineOverlay :: sAction = SHOW sData = 1\|"
    $menu = "\[asset-open\] \S*\\limitedpausemenu\.big[\s\S]*Flow menu change: true"
    for ($round = 1; ; $round++) {
        $leaveFrom = @{ 1 = (LogSize 1); 2 = (LogSize 2) }
        $sharedPause = { @(1, 2 | Where-Object { (LogFrom $_ $leaveFrom[$_]) -match $shared }).Count -gt 0 }
        foreach ($n in 1, 2) {
            for ($try = 1; -not (& $sharedPause); $try++) {
                Go "Player$n in the pause menu" $n @("START") "$menu|$shared"
                if (& $sharedPause) { break }
                $from = LogSize $n
                Send $n @("wait 1000", "shot p$($n)_pause", "DOWN", "wait 500", "A")
                $end = $clock.Elapsed.TotalSeconds + 4
                while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom $n $from) -notmatch "Flow popup change: true") { Pause 0.25 }
                if ((LogFrom $n $from) -match "Flow popup change: true") { Say "Player$n asked to quit"; break }
                if ($try -ge 3) { Shot "p_99_stuck"; Pause 2; throw "Player$n never reached the quit prompt" }
            }
        }
        if (-not (& $sharedPause)) { break }
        Say "a stoppage put both copies in the game's shared pause"
        if ($round -ge 2) { Shot "p_99_stuck"; Pause 2; throw "the shared pause came again during the leave" }
        Until "the shared pause ended on both copies" 45 {
            @(1, 2 | Where-Object { (LogFrom $_ $leaveFrom[$_]) -notmatch "$shared[\s\S]*Handle_OnlineOverlay :: sAction = HIDE" }).Count -eq 0
        }
        Pause 3
        Both @("shot p_17a_after_shared_pause")
    }
    Shot "p_17_quit"
    $script:roomsBefore = @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: joinRoom" -ErrorAction SilentlyContinue).Count
    $script:leftFrom = LogSize 1
    Both @("wait 500", "UP", "wait 400", "A")
    Until "Blaze ended game $game (both left)" 30 { Blaze "drain: game $game \(.*\) done" }
    $script:leftOk = $true
}
# Leaving puts the players back in the lobby room they came from. Both confirm at once, so either
# may leave second and first get "You have lost your connection to the other player(s)" (OK): a
# popup on Player1 after its confirm is that one, and A clears it (run switch-rust-to-cs).
function BackToRoom {
    $script:popupCleared = $false
    Until "Player1 back in the room" 30 {
        if (-not $script:popupCleared -and (LogFrom 1 $leftFrom) -match "Flow popup change: true") {
            Say "Player1 left second: OK on the lost connection popup"
            Send 1 @("wait 500", "A"); $script:popupCleared = $true
        }
        @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: joinRoom" -ErrorAction SilentlyContinue).Count -gt $roomsBefore -and
            (LogFrom 1 $leftFrom) -match "\[asset-open\] \S*\\lobby\\room\.big[\s\S]*onAnimateInComplete"
    }
    Both @("shot p_18_left")
}
# Player3, the fresh copy: it boots now and waits at the title (no START) until it is to sign in.
$p3Started = $false
function HasProfile([int]$n) { [bool](Get-ChildItem (Join-Path $ol "p$n\user") -Recurse -Depth 4 -Filter "PROFILE*" -ErrorAction SilentlyContinue | Select-Object -First 1) }
function StartFresh {
    $api = "http://127.0.0.1:8470/api"
    try { Invoke-RestMethod "$api/register" -Method Post -ContentType "application/json" -TimeoutSec 10 -Body (@{ username = "Player3"; password = "online-test" } | ConvertTo-Json) | Out-Null } catch { }
    $token = (Invoke-RestMethod "$api/login" -Method Post -ContentType "application/json" -TimeoutSec 10 -Body (@{ username = "Player3"; password = "online-test" } | ConvertTo-Json)).token
    $dir3 = Join-Path $ol "p3"
    Remove-Item (Join-Path $dir3 "*.png"), (Join-Path $dir3 "nhllegacy_p3.log") -ErrorAction SilentlyContinue
    # Fast boot never ends for a profile still at the first-run prompts (STATUS known bugs).
    $fast = $env:NHL_FAST_BOOT
    if (-not (HasProfile 3)) { Remove-Item Env:NHL_FAST_BOOT -ErrorAction SilentlyContinue }
    & (Join-Path $PSScriptRoot "online_local.ps1") -GameRoot $GameRoot -Exe $Exe -Count 3 -Only 3 -DevPad -Accounts ",,$token" | Out-Null
    if ($fast) { $env:NHL_FAST_BOOT = $fast }
    $script:p3Started = $true
    Say "fresh copy Player3 started"
}
# After the match on the draining slot a (the stand-in keeps it running): Player1 goes back to the
# lobby and tries to create a session, the stand-in leaves and slot a exits, then a fresh copy
# signs in to slot b.
function AfterSwitch {
    $refusals = @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: (createGame|resetDedicatedServer) refused" -ErrorAction SilentlyContinue).Count
    $rooms = if ($ToEnd) { @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: joinRoom" -ErrorAction SilentlyContinue).Count } else { $roomsBefore }
    if ($ToEnd) {
        # The post-game screens (Advance), then back out of the box score to the lobby room.
        $post = @(); foreach ($i in 1..5) { $post += @("A", "wait 4000", "shot p_11_a$i") }
        foreach ($i in 1..3) { $post += @("B", "wait 5000", "shot p_11_b$i") }
        Send 1 $post
        Pause 40
    } else { BackToRoom }
    $back = @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: joinRoom" -ErrorAction SilentlyContinue).Count -gt $rooms
    Say "Player1 back in a lobby room: $back"
    WindowShot 1 "11_back"
    if ($gated) {   # Create Session, as before the match
        Go "Player1's create session screen" 1 @("X") "\[asset-open\] \S*\\createsessionscreen\.big[\s\S]*onAnimateInComplete"
        $from = LogSize 1
        Send 1 @("A")
    } else { Send 1 @("X", "wait 5000", "A", "wait 3000", "shot p_12_create") }
    $end = $clock.Elapsed.TotalSeconds + 30
    while ($clock.Elapsed.TotalSeconds -lt $end -and @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: (createGame|resetDedicatedServer) refused" -ErrorAction SilentlyContinue).Count -le $refusals) { Pause 0.5 }
    $script:refused = @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "Player1: (createGame|resetDedicatedServer) refused" -ErrorAction SilentlyContinue).Count -gt $refusals
    Say "Player1 new session refused on slot a: $refused"
    if ($gated) {   # the refusal's popup
        $end = $clock.Elapsed.TotalSeconds + 10
        while ($clock.Elapsed.TotalSeconds -lt $end -and (LogFrom 1 $from) -notmatch "Flow popup change: true") { Pause 0.25 }
        Pause 1.5
        Send 1 @("shot p_12_refused"); WindowShot 1 "12_refused"
    } else {
        Pause 4
        WindowShot 1 "12_refused"
        Pause 6
        Send 1 @("shot p_13_after_refusal"); WindowShot 1 "13_after_refusal"
    }
    # The other match on slot a ends: slot a exits.
    New-Item -ItemType File $release -Force | Out-Null
    $from = @{ 1 = (LogSize 1); 2 = (LogSize 2) }
    Until "slot a exited" 60 { $slotA.HasExited }
    $script:slotAExit = $slotA.ExitCode
    Say "slot a exit code $slotAExit ($((Select-String -Path (Join-Path $test 'blaze\blaze.log') -Pattern 'drain: exiting: .*' | Select-Object -Last 1).Matches[0].Value))"
    # What the players see once their server is gone (a popup), then the scorebug notices if the
    # game's 60 s poll (chat.cpp UpdateNotice) hasn't shown them yet.
    $end = $clock.Elapsed.TotalSeconds + 15
    while ($clock.Elapsed.TotalSeconds -lt $end -and @(1, 2 | Where-Object { (LogFrom $_ $from[$_]) -notmatch "Flow popup change: true" }).Count) { NoticeShots; Pause 0.25 }
    Pause 1.5
    foreach ($n in 1, 2) { Send $n @("shot p_14_slot_a_gone"); WindowShot $n "14_slot_a_gone" }
    $end = $switched + 80
    while ($clock.Elapsed.TotalSeconds -lt $end -and $noticeShot.Count -lt 2) { NoticeShots; Pause 0.5 }
    # The players close the game; the fresh copy signs in through the redirector.
    Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'" | Where-Object { $_.CommandLine -like "*online-local\p[12]\user*" } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
    Say "Player1 and Player2 closed"
    if (-not $p3Started) { StartFresh }
    $dir3 = Join-Path $ol "p3"
    $b = Join-Path $test "blaze-b\blaze.log"
    $t3 = @{ last = -9 }
    Until "Player3 past the title" 150 {
        if (-not (Has (Join-Path $dir3 "nhllegacy_p3.log") "\[db-open\] db\\nhlng\.db")) { Send 3 @("A 100") }
        elseif ((Draws 3) -ge 55 -and (Draws 3) -lt 85 -and $clock.Elapsed.TotalSeconds - $t3.last -ge 3) { Send 3 @("START"); $t3.last = $clock.Elapsed.TotalSeconds }
        (Draws 3) -ge 85
    }
    $end = $clock.Elapsed.TotalSeconds + 30
    while ($clock.Elapsed.TotalSeconds -lt $end -and -not (Has $b "Player3: logged in")) { Pause 0.5 }
    if (-not (Has $b "Player3: logged in")) { Send 3 @("A", "wait 8000", "A", "wait 8000", "A", "wait 8000", "A", "wait 10000", "A") }
    Until "Player3 signed in to slot b" 120 { Has $b "Player3: logged in" }
    if ($gated) {
        WaitMainMenu 3
        Send 3 @("shot p_16_fresh_main")
        Pause 1
    } else {
        Send 3 @("wait 8000", "shot p_16_fresh_main")
        Pause 15
    }
    WindowShot 3 "16_fresh_main"
    $script:freshOk = (Has $b "Player3: logged in") -and -not (Has (Join-Path $test "blaze\blaze.log") "Player3")
    Say "fresh copy on slot b only: $freshOk; slot a exit code: $slotAExit"
}

if ($Lock) {
    # Its folder first (otherwise every attempt fails as if held), and a deadline: a rig that
    # crashed leaves the file behind.
    if (Split-Path $Lock) { New-Item -ItemType Directory -Force (Split-Path $Lock) | Out-Null }
    $lockEnd = (Get-Date).AddHours(2)
    while ($true) {
        try { New-Item -ItemType File $Lock -ErrorAction Stop | Out-Null; break }
        catch {
            if ((Get-Date) -gt $lockEnd) { throw "lock $Lock held for 2 h (delete it if no rig runs)" }
            Write-Host "[otp-match] waiting for $Lock"; Start-Sleep -Seconds 15
        }
    }
}
$clock = [Diagnostics.Stopwatch]::StartNew()
$ok = $false
$argText = ($PSBoundParameters.GetEnumerator() | ForEach-Object { "-$($_.Key) $($_.Value)" }) -join " "
Set-Content -Path $summary -Value ("otp_match.ps1 {0} at {1:yyyy-MM-dd HH:mm:ss}, exe {2}" -f $argText, (Get-Date), $Exe)
try {
    foreach ($n in 1, 2, 3) {
        # The game appends to its log: an old one would fool Draws and the "mark done" wait.
        Remove-Item (Join-Path $ol "p$n\*.png"), (Join-Path $ol "p$n\probe_*.*"),
            (Join-Path $ol "p$n\nhllegacy_p$n.log") -ErrorAction SilentlyContinue
    }
    # Three copies uncapped want ~5 cores each; 60 fps leaves this PC's CPU to the sims.
    # The launcher's setting is untouched. -Env NHL_FPS_CAP=-1 runs uncapped.
    $env:NHL_FPS_CAP = "60"
    $env:NHL_TEST_LIGHT = "1"   # lighter copies (tools\e2e\online_local.ps1); -Env NHL_TEST_LIGHT=0 for full speed
    if ($HandsOn -gt 0) { $env:NHL_DEV_PAD_REAL = "1"; $env:NHL_INPUT_FOCUS = "1" }   # a person plays one copy
    # The menu gates read the front end's trace. Fast boot (~12 s less to the title) only when
    # every copy's profile is past the first-run prompts (it never ends before them).
    # The welcome and room gates wait for [asset-open] lines too: set here, not left to the shell.
    if ($PointerMenu -or $CustomLobby) { $env:NHL_TILE_TRACE = "1"; $env:NHL_DEV_PAD_KBM = "1"; $env:NHL_MENU_KBM_LOG = "1" }
    if ($gatedMenu) { $env:NHL_APT_TRACE = "1"; $env:NHL_LOG_ASSET_OPENS = "1" }
    # The full-screen RinkSide menu is opt-in for players: off unless a step tests it.
    $env:NHL_FULLSCREEN_MENU = if ($fullMenu) { "1" } else { "0" }
    if ($Churn) { $env:NHL_TEST_WHISTLE = "45" }
    $env:NHL_3V3_TRACE = "1"  # who is on the ice and in the box: a bench or box verdict needs it
    if (-not $Observer -and @($copyList | Where-Object { -not (HasProfile $_) }).Count -eq 0) { $env:NHL_FAST_BOOT = "4" }
    # The update notice: the game asks every 60 s unless told otherwise (chat.cpp).
    if ($SwitchAt -ge 0) { $env:NHL_UPDATE_POLL_S = "5" }
    if ($FriendsOnly) { $env:RINKSIDE_TEST_FRIENDS_ONLY = "1" }
    foreach ($kv in ($Env -split "," | Where-Object { $_ })) {
        $k, $v = $kv -split "=", 2
        Set-Item -Path "Env:$k" -Value $v
    }
    if ($Direct) { $env:NHL_DIRECT = "force" }
    if ($PeerTunnel) { $env:NHL_DIRECT = "0" }
    if ($DirectCut -ge 0) { $env:NHL_DIRECT_CUT_AFTER = "$DirectCut" }
    # Blaze (and the relays in its process) take observers with this key (Program.InitConfig).
    if ($Observer -or $watch) { $env:NHL_DEDICATED_OBSERVER_KEY = $obsKey }
    if ($ArcadeThrees) { $env:NHL_TEST_SKATERS = "33" }
    elseif ($ThreeOnThree) { $env:NHL_TEST_SKATERS = "3" }
    # Blaze's attribute alone leaves the game clock at 20 minutes a period: every copy also caps it.
    if ($PeriodMinutes -gt 0) { $env:NHL_TEST_PERIOD_LENGTH = "$PeriodMinutes"; $env:NHL_TEST_PERIOD_SECONDS = "$(60 * $PeriodMinutes)" }
    # The match server's watcher lists and Watch button use Blaze's API with the same key.
    if ($watch) { $env:RINKSIDE_BLAZE_API = "http://127.0.0.1:8082/nhl14"; $env:RINKSIDE_OBSERVER_KEY = $obsKey }
    # The game appends to its log across runs: a check would match an earlier run's lines (run r13:
    # Player4's "choosing a position" from a past run made the rig press A before its chooser opened).
    foreach ($n in $copyList) { Remove-Item (Join-Path $ol "p$n\nhllegacy_p$n*.log") -ErrorAction SilentlyContinue }
    & (Join-Path $PSScriptRoot "online_test.ps1") -Otp -VersusRelay:($Versus -and -not $PeerTunnel) -Tunnel:$Tunnel -Count $copyList.Count -Exe $Exe -GameRoot $GameRoot -Slots:$Slots -Database $Database -BlazeApi:$BlazeApi | Out-Null
    Say "started"
    if ($JoinerInvite -or $FriendsOnly) {   # Player2 (-FriendsOnly: Player1) and Player3 friends (a request each way makes them friends)
        $api = "http://127.0.0.1:8470"
        $friend = if ($FriendsOnly) { "Player1" } else { "Player2" }
        foreach ($pair in @(@($friend, "Player3"), @("Player3", $friend))) {
            $token = (Invoke-RestMethod "$api/api/login" -Method Post -ContentType "application/json" -Body (@{ username = $pair[0]; password = "online-test" } | ConvertTo-Json)).token
            $r = Invoke-RestMethod "$api/api/friends" -Method Post -Headers @{ Authorization = "Bearer $token" } -ContentType "application/json" -Body (@{ username = $pair[1] } | ConvertTo-Json)
            Say "$($pair[0]) befriends $($pair[1]): $($r.status)"
        }
    }
    # Slot b on slot a's database, as two slots share one on a server.
    if ($SwitchAt -ge 0) { & (Join-Path $PSScriptRoot "online_test.ps1") -StartSlot b -Otp -VersusRelay:$Versus -Database $Database | Out-Null }

    # A at the language picker (it ignores START and moves on by itself only after ~30 s) until
    # the legal screen opens db\nhlng.db (launch_time.ps1). Then the title: START is ignored until
    # the game is ready; the menus draw 85+ a frame, the title ~62.
    $last = @{ 1 = -9; 2 = -9; 3 = -9 }
    Until "past the title" 150 {
        foreach ($n in $copyList) {
            $legal = Has (Join-Path $ol "p$n\nhllegacy_p$n.log") "\[db-open\] db\\nhlng\.db"
            if (-not $legal) { Send $n @("A 100"); continue }
            $d = Draws $n
            if ($d -ge 55 -and $d -lt 85 -and $clock.Elapsed.TotalSeconds - $last[$n] -ge 3) {
                if ($last[$n] -lt 0) { Send $n @("shot p_01_title") }
                Send $n @("START"); $last[$n] = $clock.Elapsed.TotalSeconds
            }
        }
        @($copyList | Where-Object { (Draws $_) -lt 85 }).Count -eq 0
    }
    # A profile that never finished the first-run prompts (gamer type, gameplay style, controller
    # settings, favorite team, tutorial) stops there and never goes online, whether or not its
    # folder exists: answer them for a copy not signed in soon after the title.
    $end = $clock.Elapsed.TotalSeconds + 30
    while ($clock.Elapsed.TotalSeconds -lt $end -and @($copyList | Where-Object { -not (Blaze "Player$($_): logged in") }).Count -gt 0) { Pause 0.5 }
    foreach ($n in $copyList) {
        if (-not (Blaze "Player$($n): logged in")) {
            Say "Player$n at the first-run prompts"
            Send $n @("A", "wait 8000", "A", "wait 8000", "A", "wait 8000", "A", "wait 10000", "A")
        }
    }
    # Fixed waits for -ClassicMenu. The direct Lobby command works on either layout.
    $toRoom = @("wait 8000", "shot p_03_main", "Y", "wait 5000", "shot p_04_rooms",
                "DOWN", "wait 1500", "A", "wait 6000")
    if ($Versus) {
        # The menus since the revamp have no Versus Lobby: Play > Online (3 down) > Online Versus
        # Play (1 down), Ranked Quick Match is the selected tile (tools\e2e\versus_afk_queue.ps1).
        # Held presses with time between them: a tap during a menu transition is dropped.
        Until "both signed in" 120 { (Blaze "Player1: logged in") -and (Blaze "Player2: logged in") }
        WaitMainMenu 1, 2
        $toVersus = @("wait 3000", "A 150", "wait 2500", "DOWN 150", "wait 1500", "DOWN 150", "wait 1500", "DOWN 150", "wait 1500",
                      "A 150", "wait 2500", "DOWN 150", "wait 1500", "A 150")
        if ($Shootout) {   # Online Shootout: 3 down from GM Connected (Online Versus Play is 1 down)
            $toVersus = $toVersus[0..10] + @("DOWN 150", "wait 1500", "DOWN 150", "wait 1500", "DOWN 150", "wait 1500", "A 150")
        }
        Go "both at Online Versus Play" 1, 2 $toVersus "\[asset-open\] \S*\\matchmakingscreen\.big[\s\S]*onAnimateInComplete" 50
        Pause 4
        Shot "p_04_versus"
        Send 1 @("A")
        Until "Player1 searching" 20 { Blaze "Player1: searching" }
        Send 2 @("A")
        Until "matched" 40 { Blaze "match: Player[12] \(host\) vs Player[12]|Player[12] joins open game" }
        if ($Direct) { Until "Blaze chose peer hosted (direct probe)" 15 { Blaze "match: Player[12] vs Player[12]: direct .* -> peer hosted" } }
        # Select Teams, Select Jerseys: Advance (A) on both until both load the match.
        $from = @{ 1 = (LogSize 1); 2 = (LogSize 2) }
        $loading = { @(1, 2 | Where-Object { (LogFrom $_ $from[$_]) -notmatch "\[asset-open\] \S*\\loadingscreenhub\.big" }).Count -eq 0 }
        Pause 8
        Shot "p_06_teams"
        for ($try = 1; -not (& $loading); $try++) {
            if ($try -gt 30) { Shot "p_99_stuck"; Pause 2; throw "never left team select" }
            if ($try % 5 -eq 3) { Shot "p_07_select$try" }
            foreach ($n in 1, 2) { if ((LogFrom $n $from[$n]) -notmatch "\[asset-open\] \S*\\loadingscreenhub\.big") { Send $n @("A 150") } }
            Pause 3
        }
    } elseif ($gatedMenu) {
        Until "both signed in" 120 { (Blaze "Player1: logged in") -and (Blaze "Player2: logged in") }
        WaitMainMenu 1, 2
        Send 1 @("shot p_03_main"); Send 2 @("shot p_03_main")
        InviteKey "main_menu" $false
        if ($JoinerInvite -or $SessionGrid) {
            WaitMainMenu 3
        }
        if ($PointerMenu) {
            Pause 1
            WindowShot 1 "main"
            LobbyInput 1 498 506
            Pause 1
            WindowShot 1 "branch"
            if ((LogFrom 1 0) -notmatch "main menu callback: screenName=TXT_COMMUNITY") { throw "wrong menu tile" }
            Send 1 @("B")
            Pause 1
            LobbyInput 1 232 513
            Send 2 @("Y")
            Until "room lists" 10 { (LogFrom 1 0) -match "RSgrid:row" -and (LogFrom 2 0) -match "RSgrid:row" }
            Pause 1
            foreach ($n in 1,2) { LobbyInput $n 330 330 }
            Until "room browsers" 10 { (LogFrom 1 0) -match "RSgrid:open" -and (LogFrom 2 0) -match "RSgrid:open" }
            Until "both grids painted" 7 { (LogFrom 1 0) -match "RSgrid:end" -and (LogFrom 2 0) -match "RSgrid:end" }
            WindowShot 1 "browser"
            LobbyInput 1 125 665
            Until "session settings" 10 { (LogFrom 1 0) -match "createsessionscreen.big" }
            Pause 2
            WindowShot 1 "settings"
            LobbyInput 1 700 255
            Pause 1
            WindowShot 1 "setting_change"
            LobbyInput 1 480 255
            Pause 1
            LobbyInput 1 126 651
            Until "visible session" 15 { (LogFrom 2 0) -match "RSgrid:game " }
            Pause 1
            LobbyInput 2 215 236
            Pause 2
            WindowShot 2 "confirm"
            LobbyInput 2 400 345
            Until "side select" 20 { (LogFrom 2 0) -match "nhlsideselectscreen.big" }
            Pause 4
            LobbyInput 2 704 677
            Until "invite picker by mouse" 5 { (LogFrom 2 0) -match "\[online\] invite friends" }
            Pause 1
            WindowShot 2 "invites"
            Send 2 @("B 250")
            Pause 1
            LobbyInput 2 965 412
            Pause 1
            WindowShot 2 "side"
            LobbyInput 2 965 466
            Pause 1
            WindowShot 2 "position"
            LobbyInput 2 964 465
            Pause 1
            WindowShot 2 "ready"
            Until "clicked position ready" 5 { (LogFrom 2 0) -match "RSgrid:\?enter[\s\S]*RSgrid:\?position[\s\S]*RequestReady_Async" }
            LobbyInput 2 963 205
            Pause 1
            WindowShot 2 "teams"
            LobbyInput 2 953 480
            Pause 1
            WindowShot 2 "new_team"
            Send 2 @("B")
            Pause 2
            LobbyInput 2 724 320
            Pause 1
            WindowShot 2 "jerseys"
            LobbyInput 2 946 480
            Pause 1
            WindowShot 2 "new_jersey"
            Send 2 @("B")
            Pause 2
            Until "team and uniform selectors" 5 { (LogFrom 2 0) -match "_SelectTeam[\s\S]*_SelectUniform" }
            LobbyInput 2 836 51
            Until "settings by mouse" 5 { (LogFrom 2 0) -match "controller settings open" }
            LobbyInput 2 0 0 -virtualKey 34
            Until "graphics by Page Down" 5 { (LogFrom 2 0) -match "\[overlay\] page 0" }
            WindowShot 2 "graphics"
            Send 2 @("B 250")
            $ok = $true
            Say "done (pointer)"
            return
        }
        if ($CustomLobby) {
            Go "list" 1 @("wait 1200","Y") "roomlistscreen\.big[\s\S]*onAnimateInComplete" 20
            Go "create" 1 @("wait 1000","Y") "RSgrid:create" 12
            Pause 1
            WindowShot 1 "create"
            Send 1 @("A","wait 220","A","wait 220","A","START","wait 220","RIGHT","wait 220","A","wait 220","A","wait 220","A","wait 600","START")
            Pause 3
            WindowShot 1 "submitted"
            Until "custom room" 12 { (Blaze "Player1: createRoom") -and (LogFrom 1 0) -match "RSgrid:open" }
            Pause 1
            WindowShot 1 "host"
            Go "list" 2 @("wait 1200","Y") "roomlistscreen\.big[\s\S]*onAnimateInComplete" 20
            Pause 2
            WindowShot 2 "custom"
            # A click can be lost on a busy PC (run r17): up to three.
            for ($k = 0; $k -lt 3 -and (LogFrom 2 0) -notmatch "RSgrid:password"; $k++) { LobbyInput 2 323 260; Pause 3 }
            # Then the pad: DOWN to the locked lobby (the second row), A (runs r17, r18: clicks never landed).
            if ((LogFrom 2 0) -notmatch "RSgrid:password") { Say "the click did not open the password prompt: the pad"; Send 2 @("DOWN", "wait 600", "A"); Pause 3 }
            Until "password" 7 { (LogFrom 2 0) -match "RSgrid:password" }
            LobbyInput 2 0 0 "bbb"
            Pause 1
            WindowShot 2 "password"
            LobbyInput 2 325 523
            Pause 3
            if (-not (Blaze "Player2: joinRoom")) { Say "the click did not submit the password: the pad"; Send 2 @("START") }
            Until "joined custom lobby" 15 { (Blaze '"aaa": Player2 joined') -and (LogFrom 2 0) -match "RSgrid:open" }
            Pause 1
            WindowShot 2 "joined"
            # With joiners (-WatchAt): the match is made in this locked room, so joining it mid-match
            # needs the room's password (documentation/online/mid-match-join.md, "Who may join").
            if (-not $watch) {
                $ok = $true
                Say "done"
                return
            }
        } else {
        if ($SessionGrid -or $RoomCount) { ToRoom (@(1, 2) + $(if (-not $RoomFormed) { 3 })) } else { ToRoom 1, 2 }
        }
        Until "both in the room (Blaze)" 10 { (Blaze "Player1: (joinRoom|createRoom)") -and (Blaze "Player2: joinRoom") }
        InviteKey "room" $false
        if ($RoomReentry -and -not $RoomFormed) { ReenterRoom 1; $ok = $true; Say "done (room re-entry)"; return }
        WindowShot 2 "empty_sessions"
        $created = LogSize 1
        Go "Player1's create session screen" 1 @("shot p_05_room", "X") "\[asset-open\] \S*\\createsessionscreen\.big[\s\S]*onAnimateInComplete"
        if ($MidJoinsOff) {
            # Steered by the screen's own trace: down to the row, then RIGHT once (it starts on).
            $rows = { [regex]::Matches((LogFrom 1 $created), "(?m)\] highlightRow: row\.txtSetting\.text = ([^,]+),") | ForEach-Object { $_.Groups[1].Value } }
            for ($i = 0; @(& $rows)[-1] -ne "Allow Mid-Game Joining"; $i++) {
                if ($i -ge 14) { WindowShot 1 "create_rows"; throw "create screen: no Allow Mid-Game Joining row ($(@(& $rows) -join ' / '))" }
                $was = @(& $rows).Count
                Send 1 @("DOWN")
                for ($w = 0; @(& $rows).Count -le $was -and $w -lt 20; $w++) { Start-Sleep -Milliseconds 250 }
            }
            Verdict "Allow Mid-Game Joining is under Use EASHL Player" ((@(& $rows) -join "|") -match "Use EASHL Player\|(Skaters\|)?Allow Mid-Game Joining") (@(& $rows) -join " / ")
            WindowShot 1 "create_midjoins_on"
            Send 1 @("RIGHT", "wait 800")
            Pause 1.5
            WindowShot 1 "create_midjoins_off"
        }
        Send 1 @("A")                  # Create Session (defaults: Unranked)
    } else {
        $sent = @{}
        Until "both in the room" 120 {
            foreach ($n in 1, 2) {
                if (-not $sent[$n] -and (Blaze "Player$($n): logged in")) { Send $n $toRoom; $sent[$n] = $true }
            }
            P3ToMenu
            (Blaze "Player1: joinRoom") -and (Blaze "Player2: joinRoom")
        }
        Pause 2   # the room's screen
        Shot "p_05_room"
        Send 1 @("X", "wait 5000", "A")                  # Create Session (defaults: Unranked)
    }
    if (-not $Versus) {
    Until "session created" 30 { Blaze "Player1: (createGame|resetDedicatedServer)" }
    Shot "p_05b_created"
    if ($RoomCount) {
        Until "Player1's lobby labelled 1/12" 15 { Blaze "game \d+ band '5v5  1/12'" }
        Pause 2
        if (-not $RoomFormed) { WindowShot 3 "count_one" }
    }
    if ($SessionGrid) {
        Go "second host in session settings" 3 @("X") "\[asset-open\] \S*\\createsessionscreen\.big[\s\S]*onAnimateInComplete"
        Until "first session visible" 10 { (LogFrom 2 0) -match "RSgrid:game [0-9]+ 5v5 +1/12 1 12" }
        Pause 1
        WindowShot 2 "one_session"
        foreach ($i in 1..6) { Send 3 @("DOWN"); Pause 0.5 }
        Send 3 @("RIGHT","wait 750","A")
        Until "two formats in one snapshot" 15 {
            $events = ((LogFrom 2 0) -split "\r?\n" | Where-Object { $_ -match "RSgrid:" }) -join " "
            $events -match 'RSgrid:game \d+ 5v5 +1/12 1 12 (?:(?!RSgrid:).)*RSgrid:game \d+ 3v3 +1/8 1 8'
        }
        Send 2 @("RIGHT")
        Until "grid moved right" 5 { (LogFrom 2 0) -match "RSgrid:\?RIGHT" }
    }
    # Classic menu still opens the member action list. Versus
    # joins about 16 s after creation, as the old script did. Some Versus joins end in
    # "This game session is no longer available" at either delay, with the old script too.
    $settle = if ($Versus) { 9000 } else { 2000 }
    if ($fullMenu) {
        $sessionPattern = if ($ArcadeThrees) { "RSgrid:(arcade|game) [0-9]+ Arcade " } else { "RSgrid:game [0-9]+ (3v3|5v5) " }
        Until "open session in Player2's browser" 12 { (LogFrom 2 0) -match $sessionPattern }
        Pause 1
        WindowShot 2 "sessions"
        Go "Player2's join prompt" 2 @("A") "Flow popup change: true"
        WindowShot 2 "join_session"
        Send 2 @("A")
    } elseif ($gatedMenu) {
        # The room's first row is Player1's lobby ("5v5  1/12"): A, Join Game Session, OK.
        Pause 2
        WindowShot 2 "room_lobby"
        Go "Player2's member menu" 2 @("A") "\[asset-open\] \S*\\actionpopup\.big"
        Go "Player2's join prompt" 2 @("A") "Flow popup change: true"
        WindowShot 2 "join_session"
        Send 2 @("A")
    } else { Send 2 @("wait $settle", "A", "wait 3000", "A", "wait 3000", "A") }
    Until "joined" 30 { Blaze "Player2: connection to Player2 CONNECTED" }
    if ($ArcadeThrees) {
        Until "both clients in Arcade Drop-In" 25 {
            @(1,2 | Where-Object { (LogFrom $_ 0) -notmatch "Skaters '33'[\s\S]*session: 3 skaters a side \(Arcade Threes\)" }).Count -eq 0
        }
        WindowShot 2 "arcade_side_select"
    }
    if ($RoomCount) {
        Until "Player1's lobby labelled 2/12" 15 { Blaze "game \d+ band '5v5  2/12'" }
        Pause 2
        if (-not $RoomFormed) { WindowShot 3 "count_two" }
    }
    if ($RoomFormed) { ReenterRoom 0; $ok = $true; Say "done (room re-entry)"; return }
    if ($SessionGrid) {
        Until "joined the selected 3v3 session" 25 {
            (LogFrom 2 0) -match "Skaters '3'[\s\S]*nhlsideselectscreen\.big[\s\S]*onAnimateInComplete"
        }
        if ((LogFrom 2 0) -match "actionpopup\.big") { throw "Opened a member menu" }
        Pause 1
        WindowShot 2 "joined_three"
        $ok = $true; Say "done (session browser)"; return
    }
    if ($Observer -and $ObserverJoinAt -lt 0) {
        StartObserver
        # It boots and signs in first (~85 s): the players wait at side select so it joins
        # before the match, as "from the start" means (a join after the start is -ObserverJoinAt).
        Until "the observer joined" 180 { Blaze "observer @Observer1 joined in slot" }
    }
    # Sides, Set Ready, then Starting Lineups (Versus: Select Jerseys): Advance.
    if ($gated) {
        # Each takes a side (A on it); once both copies heard both picks, Set Ready below.
        Until "both at side select" 30 { @(1, 2 | Where-Object { (LogFrom $_ 0) -notmatch "\[asset-open\] \S*\\nhlsideselectscreen\.big[\s\S]*onAnimateInComplete" }).Count -eq 0 }
        if ($FormatSwitch) {
            Pause 2
            Send 1 @("LEFT"); Send 2 @("RIGHT", "wait 700", "A")
            Until "guest ready" 6 { (LogFrom 2 0) -match "RequestReady_Async" }
            Pause 2
            WindowShot 1 "five"
            Send 2 @("format 3")
            Until "guest refused" 5 { (LogFrom 2 0) -match "format 3 queued=false" }
            Send 1 @("START 250")
            Until "settings opened from controller" 5 { (LogFrom 1 0) -match "controller settings open" }
            Pause 1
            WindowShot 1 "settings"
            Send 1 @("RB 250")
            Until "graphics page" 5 { (LogFrom 1 0) -match "\[overlay\] page 0" }
            Send 1 @("B 250","wait 700","BACK 250","wait 500","LEFT 250")
            Until "lobby setup" 5 { (LogFrom 1 0) -match "lobby setup open" }
            Pause 1
            WindowShot 1 "setup"
            Send 1 @("A 250")
            Until "both on 3v3" 8 { @(1,2 | Where-Object { (LogFrom $_ 0) -notmatch "Skaters '3'" }).Count -eq 0 }
            Until "both back in the middle" 5 { @(1,2 | Where-Object { (LogFrom $_ 0) -notmatch "RequestGroup_Async: group = -1" }).Count -eq 0 }
            Pause 2
            WindowShot 1 "three"; WindowShot 2 "three"
            $rejoin = LogSize 2
            Send 1 @("RIGHT"); Send 2 @("LEFT","wait 700","A")
            Until "guest ready again on opposite team" 5 { (LogFrom 2 $rejoin) -match "RequestReady_Async" }
            Pause 2
            WindowShot 1 "picked"
            $offset = @{ 1 = (LogSize 1); 2 = (LogSize 2) }
            Send 1 @("BACK 250", "wait 500", "RIGHT 250", "wait 400", "A 250")
            Until "both back on 5v5" 8 { @(1,2 | Where-Object { (LogFrom $_ $offset[$_]) -notmatch "Skaters '5'" }).Count -eq 0 }
            Pause 2
            foreach ($n in 1,2) {
                if ((LogFrom $n $offset[$n]) -match "RequestGroup_Async: group = -1") { throw "Player$n lost its pick on expansion" }
            }
            WindowShot 1 "expanded"; WindowShot 2 "expanded"
            $ok = $true; Say "done (format switch)"; return
        }
        InviteKey "side_select" $true
        if ($JoinerInvite) {
            $f2 = LogSize 2; $f3 = LogSize 3
            Send 2 @("LS 300")
            Until "Player2's invite list" 10 { (LogFrom 2 $f2) -match "\[online\] invite friends" }
            Pause 3   # the friends load
            Send 2 @("shot p_ji_list", "A 300")
            $sent = $true
            try { Until "Player2's invite delivered" 15 { (LogFrom 2 $f2) -match "\[online\] invite to [0-9A-F]+: delivered" } } catch { $sent = $false; Say "$_" }
            Verdict "the joiner (Player2) invites Player3 from side select" $sent ((LogFrom 2 $f2) -split "`n" | Where-Object { $_ -match "\[online\] invite to" } | Select-Object -First 1)
            Send 2 @("wait 1000", "B")   # close the list
            $joined = $false
            if ($sent) {
                Until "Player3 got the invite" 15 { (LogFrom 3 $f3) -match "\[online\] Player2 invited you" }
                Pause 1
                WindowShot 3 "incoming_invite"
                Send 3 @("shot p_ji_invite", "accept")
                try { Until "Player3 at side select" 60 { (LogFrom 3 $f3) -match "\[asset-open\] \S*\\nhlsideselectscreen\.big[\s\S]*onAnimateInComplete" }; $joined = $true } catch { Say "$_" }
                Pause 3; Both @("shot p_ji_after"); Send 3 @("shot p_ji_after"); Pause 2
            }
            Verdict "Player3 joins the session from the joiner's invite" $joined
            $ok = $true; Say "done (joiner invite)"; return
        }
        $from = @{ 1 = (LogSize 1); 2 = (LogSize 2) }
        $down = @($Picks -split "," | ForEach-Object { , (@("DOWN", "wait 400") * [array]::IndexOf(@("C", "RW", "LW", "RD", "LD", "G"), $_.Trim())) })
        Send 1 (@("shot p_06_sides", "LEFT", "wait 800") + $down[0] + "A")
        Send 2 (@("shot p_06_sides", $(if ($SameSide) { "LEFT" } else { "RIGHT" }), "wait 800") + $down[1] + "A")
        Until "sides picked" 20 { @(1, 2 | Where-Object { -not ((LogFrom $_ $from[$_]) -match "Player1, key = _GI" -and (LogFrom $_ $from[$_]) -match "Player2, key = _GI") }).Count -eq 0 }
        if ($ChangeTeams) {
            Pause 1.5
            foreach ($n in 1, 2) { Send $n (@("Y", "wait 2000") + (@("DOWN", "wait 500") * ($ChangeTeams + $n - 1)) + @("A", "wait 2000", "X", "wait 1500", "DOWN", "wait 700", "shot p_07_jersey", "A", "wait 1500", "shot p_07_picked")) }
            Pause (11 + 0.7 * ($ChangeTeams + 1))
        }
    } else {
        $sides = @("wait 5000", "shot p_06_sides", "PAD", "wait 2500", "A", "wait 5000", "shot p_07_lineups", "A",
            "wait 4000", "mark lineups")
        Send 1 ($sides -replace "^PAD$", "LEFT"); Send 2 ($sides -replace "^PAD$", $(if ($SameSide) { "LEFT" } else { "RIGHT" }))
        Until "past the lineups" 40 { (Marked 1 "lineups") -and (Marked 2 "lineups") }
    }
    # Position Lock: Set Ready (position: Any). The server moves both copies off the lineups
    # together, sometimes after the press, so press again (both at once: neither was ready)
    # until the server starts the game.
    for ($try = 1; -not (Blaze "advanceGameState"); $try++) {
        if ($try -gt 6) { Shot "p_99_stuck"; Pause 2; throw "never left the lobby" }
        Shot "p_08_poslock$try"
        Both @("A")
        for ($i = 0; $i -lt 12 -and -not (Blaze "advanceGameState"); $i++) { Pause 0.5 }
    }
    }   # not -Versus
    if ($InviteKeyCheck) {
        Until "Player1's loading screen" 60 { (LogFrom 1 0) -match "\[asset-open\] \S*\\loadingscreenhub\.big" }
        InviteKey "loading" $false
    }
    if ($SwitchAt -ge 0) { PrepareSlots }
    if ($Shootout -or $Direct -or $PeerTunnel) {
        # A peer-hosted match has no game server to say "done loading" or "play started". A shootout
        # keeps this gate either way (it was peer hosted before every mode went on a game server).
        # Each copy is in play once the game presents gameplay frames after its loading screen.
        Until "both in the shootout" 150 {
            @(1, 2 | Where-Object { (LogFrom $_ 0) -notmatch "loadingscreenhub\.big[\s\S]*\[frame-pacing\] game present interval 1" }).Count -eq 0
        }
    } else {
    Until "loaded" 90 { Blaze "All players are done loading" }
    # The intro: skip it until the puck drops.
    $script:skip = -9
    Until "play started" 60 {
        if ($clock.Elapsed.TotalSeconds - $script:skip -ge 2) { Both @("A"); $script:skip = $clock.Elapsed.TotalSeconds }
        Blaze "game \d+: play started"
    }
    if ($Versus -and $BlazeApi) {
        # A match in progress takes joins only in Team Play (mid-match-join.md): the list and /api/join say no.
        Pause 12   # Blaze posts its games every 5 s
        try {
            $g = @((Invoke-RestMethod "http://127.0.0.1:8470/api/lobbies" -TimeoutSec 5).games) | Select-Object -First 1
            $versusJoin = $g.join
            $versusAnswer = JoinAs "Player3" "$($g.id)" "any"
        } catch { Say "lobbies: $_" }
    }
    }
    Shot "p_09_play"
    if ($Slots) {   # slot a's process, for its exit code
        $slotA = Get-Process -Id ([int](Get-Content (Join-Path $test "blaze\blaze.pid"))); $null = $slotA.Handle
    }
    $what = if ($ToEnd) { "to the end, at most $Seconds s" } elseif ($SwitchAt -ge 0) { "$SwitchAt s, then $Seconds s after the switch" } else { "$Seconds s" }
    Say "on the ice: playing $what"
    # Each copy skates its player around (different patterns, so the inputs differ).
    $moves = @{ 1 = @("LX 24000 1500", "LY 24000 1500", "A", "LX -24000 1500", "LY -24000 1500", "X")
                2 = @("LY -24000 1200", "LX -24000 1200", "X", "LX -24000 600", "LY 24000 1200", "LX 24000 1200", "A", "LX 24000 600") }  # never at P1's press: the probe times any pad's
    $moves[3] = $moves[1]; $moves[4] = $moves[2]   # joiners, once they play (-ToEnd)
    if ($Churn) { Churn } elseif ($Afk) {
        Say "Player1 lets go of the controller"
        $script:sentAt = -99
        # Player2 plays on meanwhile, 8 s of moves at a time.
        $play = { if ($clock.Elapsed.TotalSeconds - $sentAt -ge 8) { $script:feedQ[2] = @($moves[2]); $script:sentAt = $clock.Elapsed.TotalSeconds }; Feed 2 }
        Until "Player1 is warned" ($AfkSeconds + 150) { & $play; (LogFrom 1 0) -match "\[match-notice\] Are you still there" }
        WindowShot 1 "afk_warned"
        Until "Player1 is taken out" ($AfkSeconds + 60) { & $play; (LogFrom 1 0) -match "\[afk\] server: out" }
        Pause 3
        foreach ($n in 1, 2) { WindowShot $n "afk_out" }
        Pause 5
        foreach ($n in 1, 2) { WindowShot $n "afk_after" }
        # Blaze waits 30 s for the reports before the forfeit goes to the match server.
        Until "the match server has the match" 60 {
            $script:afkMatch = "$(py -c "import sqlite3,sys; print(*sqlite3.connect('file:'+sys.argv[1]+'?mode=ro',uri=True).execute('SELECT m.status, u.username FROM matches m LEFT JOIN users u ON u.id = m.forfeit_by').fetchall())" (Join-Path $test "matchserver.db").Replace('\', '/'))"
            [bool]$afkMatch.Trim()
        }
    } elseif ($ToEnd -or $SwitchAt -ge 0) {
        # 8 s of moves at a time, so little is left queued when the match ends (or the players
        # leave); the A presses take the intermissions too.
        $script:sentAt = -99; $script:chunk = 0
        $playStart = $clock.Elapsed.TotalSeconds
        $game = [regex]::Match((Get-Content (Join-Path $test "blaze\blaze.log") -Raw), "game (\d+): play started").Groups[1].Value
        $end = if ($ToEnd) { "the match's end (both reports in)" } else { "$Seconds s of play after the switch" }
        Until $end ($(if ($ToEnd) { $Seconds } else { $SwitchAt + $Seconds }) + 30) {
            NoticeShots
            if ($watch) {
                # A whole match with joins (-ToEnd): the list joins (-JoinSeat / -SecondJoiner) or Watch.
                P3ToMenu
                if (-not $obsStarted -and $clock.Elapsed.TotalSeconds - $playStart -ge $WatchAt -and $p3MenuAt -ge 0 -and
                    $clock.Elapsed.TotalSeconds - $p3MenuAt -ge 10 -and
                    (-not $SecondJoiner -or ($p4MenuAt -ge 0 -and $clock.Elapsed.TotalSeconds - $p4MenuAt -ge 10))) { Watch }
                Reoffer
                JoinerQuit
            }
            $after = if ($switched -ge 0) { $clock.Elapsed.TotalSeconds - $switched } else { -1 }
            # Without -ToEnd no chunk may run past the leave (the pause menu would get its presses).
            if ($clock.Elapsed.TotalSeconds - $sentAt -ge 8 -and ($ToEnd -or $switched -lt 0 -or $after + 8 -le $Seconds)) {
                # Every other chunk (8 s too) skates straight up and shoots: a tied match goes to
                # a shootout, and the shooter at centre ice never moves on the patterns above
                # (run chat-check-1209-vs4 stalled there). One attempt pattern missed every round
                # (vs6: sudden death without end), so they vary: shot from the slot, deke right,
                # deke left; a pull-back-then-forward slap shot in two (the plain flick never shot in vs7).
                $attempts = @(@("LY 32767 1500", "RY -32767 400", "RY 32767 200", "wait 5900"),
                              @("LY 32767 2000", "LX 32767 400", "RY -32767 400", "RY 32767 200", "wait 5000"),
                              @("LY 32767 2000", "LX -32767 400", "RY 32767 250", "wait 5350"))
                foreach ($n in @(1, 2) + @(JoinersPlaying)) {
                    $chunkMoves = if ($ToEnd -and $chunk % 2 -eq 1) { $attempts[(($chunk - 1) / 2 + $n) % 3] }
                                  else { $moves[$n] + @("wait 1760") }
                    if ($n -eq $HandsOn) { continue }   # a person plays this copy
                    $script:feedQ[$n] = @($chunkMoves + $(if ($chunk % 8 -eq 7) { @("shot p$($n)_play_$chunk") } else { @() }))
                }
                $script:sentAt = $clock.Elapsed.TotalSeconds; $script:chunk++
            }
            foreach ($n in @($feedQ.Keys)) { Feed $n }
            if ($ChatCheck -and $chatPlayFrom -lt 0 -and $clock.Elapsed.TotalSeconds - $playStart -ge 20) { ChatInPlay }
            if ($SwitchAt -ge 0 -and $switched -lt 0 -and $clock.Elapsed.TotalSeconds - $playStart -ge $SwitchAt) {
                SwitchSlots
                if (-not $ToEnd) { StartFresh }
            }
            if ($ToEnd) {
                @(Select-String -Path (Join-Path $test "blaze\blaze.log") -Pattern "submitGameReport \[" -ErrorAction SilentlyContinue |
                    Where-Object { $_.Line -like "*<- req*" }).Count -ge 2
            } else { $after -ge $Seconds -and $clock.Elapsed.TotalSeconds - $sentAt -ge 8 }
        }
        if ($ToEnd) {
            Pause 10   # the last moves queued run out
            Shot "p_10_end"
            foreach ($n in 1, 2) { WindowShot $n "10_end" }
            if ($ChatCheck) { ChatAfterMatch }
            for ($i = 1; $i -le $PostGame; $i++) {
                # The window capture first (it has the overlay, e.g. the post-match level card), then
                # the pad's shot (the game's own frame) and A.
                foreach ($n in 1, 2) { WindowShot $n "post_$i" }
                foreach ($n in 1, 2) { Send $n @("shot p$($n)_post_$i", "A") }
                Pause 4
            }
        } else { LeaveMatch }
        if ($SwitchAt -ge 0) { AfterSwitch }
    } else {
    foreach ($n in 1, 2) {
        $plan = @("mark ingame")
        $loops = [int]($Seconds / 8)
        for ($i = 0; $i -lt $loops; $i++) {
            $plan += $moves[$n] + @("wait 1760")   # 8 s a loop
            if ($i % 8 -eq 7) { $plan += "shot p$($n)_play_$i" }
        }
        $script:feedQ[$n] = @($plan + @("shot p_10_end", "mark done"))
    }
    $playStart = $clock.Elapsed.TotalSeconds
    Until "the end of play" ($Seconds * 2 + 120) {   # intermissions hold the moves (Feed)
        if ($Observer -and -not $obsStarted -and $clock.Elapsed.TotalSeconds - $playStart -ge $ObserverJoinAt) { StartObserver }
        P3ToMenu
        Player2Quit
        if ($watch -and -not $obsStarted -and $clock.Elapsed.TotalSeconds - $playStart -ge $WatchAt -and
            $p3MenuAt -ge 0 -and $clock.Elapsed.TotalSeconds - $p3MenuAt -ge 10) {
            if ($JoinFromLobby -and $gated) {
                # As Player2 joined: the room, Player1 (in the match) > Join Game Session > OK, each
                # press once the screen takes it.
                $script:joinStartAt = $clock.Elapsed.TotalSeconds
                ToRoom 3
                # The row's label is the room script's (WithSessionGrid, every 500 ms), drawn by RinkSide's
                # menus: a window capture after it has run shows it as players see it.
                Pause 2
                WindowShot 3 "p3_lb_1_room"
                Go "Player3's game menu" 3 @("shot p3_lb_1_room", "A") "\[asset-open\] \S*\\actionpopup\.big"
                Go "Player3's join prompt" 3 @("shot p3_lb_2_member", "A") "Flow popup change: true"
                Send 3 @("shot p3_lb_3_join", "A", "wait 8000", "shot p3_lb_4_joined")
                $script:obsStarted = $true
                $script:obsShotAt = $clock.Elapsed.TotalSeconds
                Say "Player3 asked to join mid-game from the Team Play Lobby room"
            } elseif ($JoinFromLobby) {
                # From the main menu (P3ToMenu) to the Team Play Lobby room, as the players went.
                # Longer gaps between Player3's presses: on a busy PC a DOWN 0.8 s after the last was
                # sometimes lost and the walk ended in Search Clubs (runs 69, 76).
                Send 3 (($toRoom[5..($toRoom.Count - 1)] -replace "^wait 800$", "wait 1600" -replace "^wait 1500$", "wait 2500") + @("wait 6000", "shot p3_lb_1_room", "A", "wait 3000",
                    "shot p3_lb_2_member", "A", "wait 3000", "shot p3_lb_3_join", "A", "wait 8000", "shot p3_lb_4_joined"))
                $script:obsStarted = $true
                $script:obsShotAt = $clock.Elapsed.TotalSeconds
                $script:joinStartAt = $clock.Elapsed.TotalSeconds
                Say "Player3 goes to the Team Play Lobby room to join mid-game"
            } elseif (-not $SecondJoiner -or ($p4MenuAt -ge 0 -and $clock.Elapsed.TotalSeconds - $p4MenuAt -ge 10)) { Watch }
        }
        Reoffer
        if ($JoinFromLobby -and $obsStarted -and -not $jmSent -and
            (Has (Join-Path $ol "p3/nhllegacy_p3.log") "\[seat\] joined from the game browser")) {
            Send 3 @("wait 2000", "shot p3_lb_5_choose")
            $reached = PickSeat 3 $ChooseSeat "p3_lb_6"
            Send 3 @("wait 1500", "shot p3_lb_7_asked", "wait 6000", "shot p3_lb_8_held")
            $script:jmSent = $true
            Say "Player3's chooser opened: steered to $ChooseSeat ($reached), A"
        }
        ObserverShot
        # The players' windows (overlay included) every 10 s for 2 minutes from Player3's join:
        # what the lobby sees while a spectator joins and catches up (shots, p<N>_during_<s>.png).
        if ($watch -and $joinStartAt -ge 0) {
            $since = [int]($clock.Elapsed.TotalSeconds - $joinStartAt)
            if ($since -le 120 -and $since -ge $duringNext) {
                foreach ($n in 1, 2) { WindowShot $n "during_$since" }
                $script:duringNext = $since + 10
            }
        }
        # The "<gamertag> joined the match" card (top right, 6 s) on every copy.
        if ($watch -and -not $joinNoticeShot -and (Blaze "plays in slot")) {
            Pause 1.5
            foreach ($n in 1, 2, 3) { WindowShot $n "joined" }
            $script:joinNoticeShot = $true
        }
        if ($JoinerStrategy -and -not $stratSent -and (Blaze "plays in slot")) {
            $calls = @("wait 15000", "shot p_strat_0")
            foreach ($b in "UP", "RIGHT", "LEFT", "DOWN", "UP", "RIGHT", "LEFT", "DOWN") { $calls += @($b, "wait 2500") }
            Send 3 ($calls + @("shot p_strat_1"))
            Send 1 ($calls -replace "^wait 15000$", "wait 16000")
            $script:stratSent = $true
            Say "Player3 and Player1 call strategies and lines on the d-pad"
        }
        JoinerQuit
        if ($JoinerStick -and -not $stickSent -and (Blaze "plays in slot")) {
            $moves = foreach ($k in 1..5) { "LX 32767 2000"; "LY 32767 2000"; "LX -32767 2000"; "LY -32767 2000" }
            Send 3 $moves
            Send 1 $moves   # the same on a player who was there from the start, for comparison
            $script:stickSent = $true
            Say "Player3 is a player: skating"
        }
        # -JoinerMenu: the join from the spectator pause menu (Resume, Camera, Join Match, ...).
        if ($JoinerMenu -and $obsStarted -and -not $jmSent -and $liveAt -lt 0 -and
            (Has (Join-Path $ol "p3/nhllegacy_p3.log") "\[observer\] guest clock x1")) { $script:liveAt = $clock.Elapsed.TotalSeconds }   # not fast boot's "guest clock x1" (run r68)
        if ($JoinerMenu -and $obsStarted -and -not $jmSent -and $liveAt -ge 0 -and
            $clock.Elapsed.TotalSeconds - $liveAt -ge 10) {
            # BACK opens the chooser, PickSeat steers it (online/client/spectating/seat_request.cpp PickButton).
            Send 3 @("shot p3_jm_0_live", "BACK", "wait 1500", "shot p3_jm_1_choose")
            $null = PickSeat 3 $ChooseSeat "p3_jm_2"
            Send 3 @("wait 1500", "shot p3_jm_3_asked", "wait 4000", "shot p3_jm_4_held")
            $script:jmSent = $true
            Say "Player3 asked for a position from its spectator controls"
        }
        # -JoinerMenu: the joiner's player pause menu, item by item, then back to play.
        if ($JoinerMenu -and $stickSent -and -not $pmSent -and (Blaze "plays in slot")) {
            $walk = @("wait 45000", "START", "wait 1500", "shot p3_pm_0")
            foreach ($k in 1..7) { $walk += @("DOWN", "wait 500", "shot p3_pm_$k") }
            Send 3 ($walk + @("B", "wait 800", "B"))
            $script:pmSent = $true
        }
        foreach ($n in @($feedQ.Keys)) { Feed $n }
        Marked 1 "done"
    }
    if ($Leave) { LeaveMatch }
    }
    # The observer runs behind by the delay (and a late joiner by its fast-forward): let it catch up.
    if ($obsStarted) { Pause ([Math]::Min($obsDelay + 20, [Math]::Max(0, $Budget - 30 - [int]$clock.Elapsed.TotalSeconds))) }
    $ok = $true
    Say "done"
} catch {
    Say "FAILED: $_"
} finally {
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop | Out-Null
    Start-Sleep -Seconds 2
    # Games and servers are down: free the lock before anything below can fail.
    if ($Lock) { Remove-Item $Lock -ErrorAction SilentlyContinue }
    foreach ($n in $(if ($Churn) { $copyList } else { 1, 2, 3, 4 })) {
        if (-not $Churn -and $n -eq 3 -and -not ($obsStarted -or $watch -or $SwitchAt -ge 0 -or $JoinerInvite -or $SessionGrid)) { continue }
        if ($n -eq 4 -and $copyList -notcontains 4) { continue }
        $d = Join-Path $ol "p$n"
        # The game starts a new log at 5 MB (nhllegacy_pN.1.log is the one before): long runs need both.
        Copy-Item (Join-Path $d "nhllegacy_p$n.log"), (Join-Path $d "nhllegacy_p$n.1.log") $Out -ErrorAction SilentlyContinue
        foreach ($csv in Get-ChildItem (Join-Path $d "probe_*.*") -ErrorAction SilentlyContinue) {
            Copy-Item $csv.FullName (Join-Path $Out "p$($n)_$($csv.Name)")
        }
        foreach ($png in Get-ChildItem (Join-Path $d "*.png") -ErrorAction SilentlyContinue) {
            $name = if ($png.Name -like "p_*") { "p$n" + $png.Name.Substring(1) } else { $png.Name }
            Move-Item $png.FullName (Join-Path $shots $name) -Force
        }
    }
    Copy-Item (Join-Path $repo "out\online-test\blaze\blaze.log") $Out -ErrorAction SilentlyContinue
    if ($Slots) {
        Copy-Item (Join-Path $test "blaze-b\blaze.log") (Join-Path $Out "blaze-b.log") -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $test "redirector\blaze.log") (Join-Path $Out "redirector.log") -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $test "matchserver.log"), (Join-Path $test "tunnel.log") $Out -ErrorAction SilentlyContinue
    }
    # The observer's digests against the players' (observer-spec section 7), from p1/p2's kickoff.
    $digests = @(1..3 | ForEach-Object { Get-ChildItem $Out -Filter "p$($_)_probe_digest_*.csv" -ErrorAction SilentlyContinue | Select-Object -First 1 })
    if ($obsStarted -and @($digests | Where-Object { $_ }).Count -eq 3) {
        $compare = Join-Path $repo "tools\analysis\digest_compare.py"
        py $compare $digests[0].FullName $digests[1].FullName | Set-Content (Join-Path $Out "digest_p1_p2.txt")
        $kick = Select-String -Path (Join-Path $Out "digest_p1_p2.txt") -Pattern "kickoff: (\d+)" | Select-Object -First 1
        $kickArgs = if ($kick) { @("--kickoff", $kick.Matches[0].Groups[1].Value) } else { @() }
        foreach ($pair in @(@(0, 2, "p1_p3"), @(1, 2, "p2_p3"))) {
            py $compare $digests[$pair[0]].FullName $digests[$pair[1]].FullName @kickArgs | Set-Content (Join-Path $Out "digest_$($pair[2]).txt")
        }
        foreach ($f in "p1_p2", "p1_p3", "p2_p3") {
            $first = Select-String -Path (Join-Path $Out "digest_$f.txt") -Pattern "first differing tick|identical on every" | Select-Object -First 1
            Say "digests $f`: $(if ($first) { $first.Line } else { 'no common ticks' })"
        }
    } elseif ($obsStarted) { Say "digests: not all three copies wrote one (run with -Env NHL_PROBE=1)" }
    if (($ToEnd -or $SwitchAt -ge 0) -and $digests[0] -and $digests[1]) {
        py (Join-Path $repo "tools\analysis\digest_compare.py") $digests[0].FullName $digests[1].FullName | Set-Content (Join-Path $Out "digest_p1_p2.txt")
        $digestText = Get-Content (Join-Path $Out "digest_p1_p2.txt")
        $first = $digestText | Select-String -Pattern "first differing tick|identical on every" | Select-Object -First 1
        Say "digests p1_p2: $(if ($first) { $first.Line } else { 'no common ticks' })"
        # Identical from kickoff on: no differing tick at or after it (digest_compare counts them all,
        # a run that began before kickoff and the runs past the 40 it prints included).
        $fromKick = $digestText | Select-String -Pattern "differing ticks from kickoff: (\d+)" | Select-Object -First 1
        $digestOk = [bool]($digestText -match "identical on every") -or ($fromKick -and [int]$fromKick.Matches[0].Groups[1].Value -eq 0)
        Verdict "digests p1/p2 identical from kickoff (digest_p1_p2.txt)" $digestOk $(if ($first) { $first.Line })
        # One copy (the session's host) logs the counts; a copy out of step logs it at once.
        $syncLines = @(); $behind = 0
        foreach ($n in 1, 2) {
            $last = Select-String -Path (Join-Path $Out "nhllegacy_p$n.log") -Pattern "\[sync-check\] \d+ records.*" -ErrorAction SilentlyContinue | Select-Object -Last 1
            Say "Player$n $(if ($last) { $last.Matches[0].Value } else { 'no [sync-check] count line' })"
            if ($last) { $syncLines += "Player$n $($last.Matches[0].Value)" }
            $behind += @(Select-String -Path (Join-Path $Out "nhllegacy_p$n.log") -Pattern "\[sync-check\] record .*out of step" -ErrorAction SilentlyContinue).Count
        }
        Verdict "[sync-check] ran, nothing differed or out of step" ($syncLines.Count -and -not ($syncLines -notmatch " 0 differed") -and $behind -eq 0) "$($syncLines -join '; '); $behind out of step"
    }
    # Every Team Play run: the copies built the same teams ([match-roster], online/client/diagnostics/desync_trace.cpp:
    # each team's players by name, a '*' on a human's own; prod 2026-12-16 games 8541/8542 split at the
    # opening faceoff with different CPU players) and no copy fell out of step.
    if (-not $Versus) {
        $rosters = @{}
        foreach ($n in 1, 2) {
            $lines = @(Select-String -Path @((Join-Path $Out "nhllegacy_p$n.1.log"), (Join-Path $Out "nhllegacy_p$n.log") | Where-Object { Test-Path $_ }) -Pattern "\[match-roster\] game id \d+ slot \d+ (team \d+:.*)" -ErrorAction SilentlyContinue |
                       ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Last 2)
            $rosters[$n] = $lines -join "`n"
        }
        $same = $rosters[1] -and $rosters[1] -eq $rosters[2]
        $detail = if (-not $rosters[1] -or -not $rosters[2]) { "a copy logged no [match-roster]" }
                  elseif (-not $same) { "Player1 " + ($rosters[1] -replace "`n", " | ").Substring(0, [Math]::Min(160, $rosters[1].Length)) + " ... Player2 " + ($rosters[2] -replace "`n", " | ").Substring(0, [Math]::Min(160, $rosters[2].Length)) }
        if (-not $Churn) { Verdict "both copies built the same teams ([match-roster])" $same $detail }   # a starter who came back builds them with the joiners' players in
        $outOfStep = 0
        foreach ($n in 1, 2) {
            $outOfStep += @(Select-String -Path @((Join-Path $Out "nhllegacy_p$n.1.log"), (Join-Path $Out "nhllegacy_p$n.log") | Where-Object { Test-Path $_ }) -Pattern "\[sync-check\] record .*out of step|\[sync-vote\].*out of step" -ErrorAction SilentlyContinue).Count
        }
        Verdict "no copy out of step ([sync-check] / [sync-vote])" ($outOfStep -eq 0) "$outOfStep line(s)"
        # A stoppage gate opened only by its fallback: one copy never showed it done (a joiner's
        # copy that published nothing stalled every stoppage 90 s, run r31).
        $fallbacks = @()
        foreach ($n in 1, 2) {
            $fallbacks += @(Select-String -Path @((Join-Path $Out "nhllegacy_p$n.1.log"), (Join-Path $Out "nhllegacy_p$n.log") | Where-Object { Test-Path $_ }) -Pattern "\[story-barrier\] (\S+): .*\(fallback" -ErrorAction SilentlyContinue |
                           ForEach-Object { "Player$n " + $_.Matches[0].Groups[1].Value })
        }
        Verdict "no stoppage waited for its fallback ([story-barrier])" ($fallbacks.Count -eq 0) (($fallbacks | Select-Object -First 4) -join ", ")
        # The relay's own vote sees every slot, a joiner's too, which the players' logs do not
        # call out (run r47: a rejoiner out of step 37 times, the players' verdict passed).
        $relayDesync = @(Select-String -Path (Join-Path $Out "blaze.log") -Pattern "DESYNC .* out of step" -ErrorAction SilentlyContinue)
        # -Churn: only one that lasted (rig/churn.ps1); the clock of an open one runs on after the match, so it counts.
        $lasting = if ($Churn) { @(DesyncSpells (Join-Path $Out "blaze.log") | Where-Object { $_ -gt 20000 }).Count } else { $relayDesync.Count }
        Verdict "no player out of step at the relay (DESYNC)" ($lasting -eq 0) "$($relayDesync.Count) line(s)"
        if ($Churn) {
            # What a joiner's copy cannot see for itself: the teams, whose entry it takes, whose tag it draws.
            $logs = @(Get-ChildItem (Join-Path $Out "nhllegacy_p*.log"))
            $all = @($logs | Select-String -Pattern "\[teams\] (this match|from the players): (.*)" | ForEach-Object { $_.Matches[0].Groups[2].Value })
            $kinds = @($all | Sort-Object -Unique)
            Verdict "every copy played the same two teams and jerseys ([teams])" ($all.Count -ge 3 -and $kinds.Count -eq 1) "$($all.Count) copies: $($kinds -join ' / ')"
            # The first line tells two teams' data apart; a hand-over logs the lines the club's players made instead.
            $data = @($logs | Select-String -Pattern "team (\d first line from its team data: .*)" | ForEach-Object { $_.Matches[0].Groups[1].Value } | Where-Object { $_ -notmatch "C 1 RW 2 LW 0 RD 13 LD 12" })
            Verdict "every copy played with the same team data" ($data.Count -ge 6 -and @($data | Sort-Object -Unique).Count -eq 2) (@($data | Sort-Object -Unique) -join ' / ')
            # The files a match loads name its arena, ice, jerseys, logos and gear: a joiner sees what the players see. The fans' clothes are each copy's own draw.
            $files = @{}
            # A long match's log is in several files (nhllegacy_p1.1.log, ...): one list a copy.
            foreach ($copy in @($logs | Group-Object { $_.Name -replace "\..*" })) {
                $files[$copy.Name] = @(Select-String -Path $copy.Group.FullName -Pattern "asset-open\] (rendering\\\S+)" | ForEach-Object { $_.Matches[0].Groups[1].Value } |
                                      Where-Object { $_ -match "logo|jersey|arena|rink|ice|uniform" -and $_ -notmatch "\\crowd\\" } | Sort-Object -Unique)
            }
            $other = @(); $mine = $files["nhllegacy_p1"]
            foreach ($name in $files.Keys) { if ($files[$name].Count) { $other += @(Compare-Object $mine $files[$name] | ForEach-Object { "$name $($_.SideIndicator) $($_.InputObject)" }) } }
            Verdict "every copy loaded the same jerseys, logos and arena" ($mine.Count -ge 50 -and $other.Count -eq 0) "$($mine.Count) files; $(($other | Select-Object -First 4) -join ', ')"
            $taken = @($logs | Select-String -Pattern "team \d entry \d had owner")
            Verdict "nobody was given a position a human was playing" ($taken.Count -eq 0) "$($taken.Count) line(s)"
            # The match runs on each human's control settings (midjoin_controls.cpp): a joiner's are his own on every copy.
            $plays = @{}
            foreach ($log in $logs) {
                foreach ($m in Select-String -Path $log -Pattern "\[controls\] (\S+) plays with (\d+)") { $plays[$m.Matches[0].Groups[1].Value] = @($plays[$m.Matches[0].Groups[1].Value]) + $m.Matches[0].Groups[2].Value | Where-Object { $_ } | Sort-Object -Unique }
            }
            $mixed = @($plays.Keys | Where-Object { @($plays[$_]).Count -ne 1 })
            Verdict "every copy played each joiner with the same control settings" ($mixed.Count -eq 0) (($plays.Keys | Sort-Object | ForEach-Object { "$_ $($plays[$_] -join '/')" }) -join ', ')
            $changed = @($logs | Select-String -Pattern "\[controls\] the saved settings changed")
            Verdict "nobody's saved control settings changed" ($changed.Count -eq 0) "$($changed.Count) change(s)"
            $tags = @{}
            foreach ($log in $logs) {
                foreach ($m in Select-String -Path $log -Pattern "indicator label for gamertag (Player\d+)") { $tags["$($log.BaseName)"] = @($tags["$($log.BaseName)"]) + $m.Matches[0].Groups[1].Value | Where-Object { $_ } | Sort-Object -Unique }
            }
            Say "name tags drawn: $(($tags.Keys | Sort-Object | ForEach-Object { "$_ [$($tags[$_] -join ' ')]" }) -join ', ')"
        }
        # A copy whose sim thread is held at a faceoff keeps its last cut-in camera while the others play
        # (run s11: 4745 ms, "zoomed in on the ice" at a period's start); [versus-pace] logs how long.
        $held = 0
        foreach ($n in 1, 2) {
            $late = @(Select-String -Path (Join-Path $Out "nhllegacy_p$n*.log") -Pattern "\[versus-pace\] send clock (\d+) ms behind" -ErrorAction SilentlyContinue | ForEach-Object { [int]$_.Matches[0].Groups[1].Value })
            if ($late) { $held = [Math]::Max($held, ($late | Measure-Object -Maximum).Maximum) }
        }
        Verdict "no player's copy was held up in play ([versus-pace])" ($held -lt 2500) "longest $held ms"
        # A human whose skater the game left out of its lines (the penalty kill of run u3, a player's report).
        $benched = @(Select-String -Path (Join-Path $Out "nhllegacy_p1*.log") -Pattern "a human sat on the bench for 10 s of play: .*" -ErrorAction SilentlyContinue)
        Verdict "no human sat on the bench while a CPU played ([lines])" ($benched.Count -eq 0) $(if ($benched) { "$($benched.Count) times, first $($benched[0].Matches[0].Value)" })
        $short = @(Select-String -Path (Join-Path $Out "nhllegacy_p1*.log") -Pattern "a team is a skater short: .*" -ErrorAction SilentlyContinue)
        Verdict "both teams played with their strength ([lines])" ($short.Count -eq 0) $(if ($short) { "$($short.Count) times, first $($short[0].Matches[0].Value)" })
    }
    # A joiner replays the players' records: its sim must match theirs at every compared record, and
    # it must make each earlier joiner's hand-over on the record the players made it. The room of
    # 2026-12-20: a second joiner made the first one's 418 records late, split, and never got in,
    # while this rig's runs with the same mismatches passed.
    if ($watch -and -not $Versus) {
        $handed = @{}
        foreach ($n in $copyList) {
            $files = @((Join-Path $Out "nhllegacy_p$n.1.log"), (Join-Path $Out "nhllegacy_p$n.log") | Where-Object { Test-Path $_ })
            if (-not $files) { continue }
            $handed[$n] = @(Select-String -Path $files -Pattern "\[midjoin\] record (\d+): team \d entry \d is (?!.*repeated from)" -ErrorAction SilentlyContinue | ForEach-Object { [int]$_.Matches[0].Groups[1].Value })
            if ($n -le 2) { continue }
            $split = @(Select-String -Path $files -Pattern "\[observer\] sync mismatch|play is (live|stopped)" -ErrorAction SilentlyContinue)
            if ($Churn) { $live = $true; $split = @($split | Where-Object { if ($_.Line -match "play is (live|stopped)") { $live = $Matches[1] -eq "live"; $false } else { $live } }) }
            else { $split = @($split | Where-Object { $_.Line -match "sync mismatch" }) }
            Verdict "Player$n replayed the match in step ([observer] sync mismatch)" ($split.Count -eq 0) "$($split.Count) line(s)$(if ($split) { ', first ' + ($split[0].Line -replace '.*mismatch ', '').Substring(0, 60) })"
        }
        foreach ($n in @($handed.Keys | Where-Object { $_ -ne 1 } | Sort-Object)) {
            $late = @($handed[$n] | Where-Object { $handed[1] -notcontains $_ })
            # A copy that joined twice also logs its first look at the match; the marathon checks the live ones.
            if ($Churn) { continue }
            Verdict "Player$n made every hand-over on Player1's record" ($late.Count -eq 0) "Player$n $($handed[$n] -join ' '); Player1 $($handed[1] -join ' ')"
        }
    }
    if ($holder -and -not $holder.HasExited) { Stop-Process -Id $holder.Id -Force -ErrorAction SilentlyContinue }
    if ($SwitchAt -ge 0) {
        Verdict "switch mid-match (slot b up, redirect, slot a draining)" ($switched -ge 0) $(if ($switched -ge 0) { "at $([int]$switched) s, $([int]($switched - $playStart)) s into play" })
        foreach ($n in 1, 2) { Verdict "Player$n scorebug notice" ([bool]$noticeShot[$n]) "shots\p$($n)_win_notice.png" }
        if (-not $ToEnd) { Verdict "both left the match, Blaze ended game $game" $leftOk }
        Verdict "Player1 refused a new session on draining slot a" ([bool]$refused) "shots\p1_win_12_refused.png"
        # The refusal's popup says so (online/client/network/version_refusal.cpp), not the outage text.
        $versionText = "Client version and server version out of sync, please update your game."
        $popup = Select-String -Path (Join-Path $Out "nhllegacy_p1.log") -SimpleMatch "[stdPopup] showBasic: msg = $versionText" -ErrorAction SilentlyContinue | Select-Object -First 1
        Verdict "Player1's refusal popup: version out of sync" ([bool]$popup) $(if ($popup) { "nhllegacy_p1.log" } else { "no showBasic line with the text" })
        Verdict "slot a exited 0 once the stand-in left" ($slotAExit -eq 0) "exit code $slotAExit"
        Verdict "fresh Player3 signed in to slot b only" ([bool]$freshOk) "shots\p3_win_16_fresh_main.png"
    }
    if ($Versus) {
        # Every online mode plays on a game server unless the direct probe chose peer hosted (-Direct)
        # or Blaze has them off (-PeerTunnel): the game's own NTOP in the setup Blaze sent.
        $want = if ($Direct -or $PeerTunnel) { "CLIENT_SERVER_PEER_HOSTED" } else { "CLIENT_SERVER_DEDICATED" }
        $got = GameTopology (Join-Path $Out "blaze.log")
        $asked = Select-String -Path (Join-Path $Out "blaze.log") -Pattern "topology asked .*" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($BlazeApi) {
            Verdict "the lobby list offers no join into a Versus match" ($versusJoin -and -not $versusJoin.ok) "$($versusJoin.why)"
            Verdict "Join into the Versus match is refused" ($versusAnswer -like "refused*") $versusAnswer
        }
        Verdict "the game's topology is $want" ($got -eq $want) "$(if ($got) { $got } else { 'no topology line' }); $(if ($asked) { $asked.Matches[0].Value })"
    }
    if ($Afk) {
        $told = Get-Content -Raw (Join-Path $Out "nhllegacy_p2.log")
        Verdict "Player2 is told, never warned nor taken out" ($told -match "\[afk\] server: gone\tPlayer1" -and $told -notmatch "Are you still there|\[afk\] server: out")
        Verdict "the match server has Player1's forfeit, not a void match" ($afkMatch -match "'Player1'" -and $afkMatch -notmatch "voided") $afkMatch
    }
    if ($Direct) {
        Verdict "Blaze chose peer hosted from the direct probe" ([bool](Select-String -Path (Join-Path $Out "blaze.log") -Pattern "match: Player[12] vs Player[12]: direct .* -> peer hosted" -ErrorAction SilentlyContinue))
        foreach ($n in 1, 2) {
            $log = Join-Path $Out "nhllegacy_p$n.log"
            Verdict "Player$n sent game traffic direct" ([bool](Select-String -Path $log -Pattern "\[direct\] .*: game traffic direct" -ErrorAction SilentlyContinue))
            if ($DirectCut -ge 0) {
                Verdict "Player$n went back through the tunnel after the cut" ([bool](Select-String -Path $log -Pattern "\[direct\] .*: game traffic back through the tunnel" -ErrorAction SilentlyContinue))
            }
        }
    }
    if ($watch -and $JoinSeat -and $JoinPassword) {
        Verdict "a wrong password is refused" ($probeWrong -like "refused*") $probeWrong
        Verdict "no password is refused" ($probeNone -like "refused*") $probeNone
    }
    if ($watch -and $JoinSeat -and $FriendsOnly) {
        Verdict "a stranger is refused" ($probeWrong -like "refused*only friends*") $probeWrong
        Verdict "the match was friends only" ([bool](Blaze "friends only \(RINKSIDE_TEST_FRIENDS_ONLY\)"))
    }
    if ($watch -and $RejoinAfterQuit) {
        Verdict "the quitter's position $JoinSeat reopened in the lobby list" ($reopenedAt -ge 0) $(if ($reopenedAt -ge 0) { "at $([int]$reopenedAt) s" })
        Verdict "Player4 took the quitter's position $JoinSeat" ([bool](Blaze "player=@?Player4 seat=$([regex]::Escape($JoinSeat)) slot=\d+: in play")) $joinAnswer4
    }
    if ($RoomCount -and -not $RoomReentry) {
        $first = [regex]::Match((Get-Content -Raw (Join-Path $repo "out\online-test\blaze\blaze.log")), "game (\d+) band '5v5  1/12'")
        $same = $first.Success -and (Blaze "game $($first.Groups[1].Value) band '5v5  2/12'")
        Verdict "Player1's lobby went from 1/12 to 2/12 as Player2 joined" $same
        # Both are plain members until Player2 joins; then Player2's row folds into Player1's lobby.
        Verdict "Player3's room folded Player2 into Player1's lobby row" ([bool](Blaze "room \d+: Player3 sees .*\+Player1\b") -and [bool](Blaze "room \d+: Player3 sees .*-Player2\b"))
    }
    if ($watch -and $JoinFromLobby) {
        # A room shows each game as one row, its first player's (rooms.rs sync): Player2 plays in
        # Player1's match, so Player3's room never lists Player2.
        $row = Blaze "room \d+: Player3 sees .*\+Player1\b"
        $second = Blaze "room \d+: Player3 sees .*\+Player2\b"
        Verdict "Player3's room showed the match as one row (Player1, not Player2)" ([bool]$row -and -not $second)
    }
    if ($watch -and $JoinRefused) {
        Verdict "the server refused Player3's join ($JoinRefused)" ($joinAnswer -like "refused*$JoinRefused*") $joinAnswer
        Verdict "Player3 never played" (-not (Blaze "Observer \[?@Player3.* plays in slot"))
    } elseif ($watch -and -not $Churn -and -not ($JoinSeat -or $JoinFromLobby -or $JoinerMenu -or $Env -match "RINKSIDE_TEST_SEAT=Player3") -and $copyList -contains 3) {
        # The website's Watch only watches: the watcher spectates and never takes a position.
        $watching = LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "Player3: spectating game \d+"
        $plays = LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "Observer \[?@Player3.* plays in slot (\d+)"
        Verdict "Watch only watched (Player3 spectated, took no position)" ([bool]$watching -and -not $plays) $(if ($plays) { "played in slot $($plays.Groups[1].Value)" })
        # Spectating at the server is not enough: a copy stuck on the loading screen passed (run vs0).
        Verdict "Player3 saw the match (level with it, past the loading screen)" ((LogFrom 3 0) -match "\[observer\] caught up")
    } elseif ($watch -and ($JoinSeat -or $JoinFromLobby -or $JoinerMenu -or $Env -match "RINKSIDE_TEST_SEAT=Player3")) {
        $plays = LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "Observer \[?@Player3.* plays in slot (\d+)"
        Verdict "Player3 took a position mid-match" ([bool]$plays) $(if ($plays) { "slot $($plays.Groups[1].Value)" })
        # The card's countdown: never up, and each number close to the wait that followed.
        $shown = @(); $live = $null
        foreach ($m in (Select-String -Path (Join-Path $ol "p3/nhllegacy_p3.log") -Pattern "^\[(\S+ \S+?)\].*\[join-card\] (?:(-?\d+) s to go|catch-up cover (off))" -ErrorAction SilentlyContinue)) {
            $t = [datetime]::Parse($m.Matches[0].Groups[1].Value)
            if ($m.Matches[0].Groups[3].Success) { if ($shown) { $live = $t; break } }
            elseif ([int]$m.Matches[0].Groups[2].Value -gt 0) { $shown += ,@($t, [int]$m.Matches[0].Groups[2].Value) }
        }
        if ($live) {
            $rise = 0; $off = 0
            for ($i = 0; $i -lt $shown.Count; $i++) {
                if ($i) { $rise = [Math]::Max($rise, $shown[$i][1] - $shown[$i - 1][1]) }
                $off = [Math]::Max($off, [Math]::Abs($shown[$i][1] - ($live - $shown[$i][0]).TotalSeconds))
            }
            # Four copies replay slower on one PC than the usual speed the estimate starts from.
            $within = if ($copyList.Count -gt 3) { 12 } else { 7 }
            Verdict "Player3's countdown never went up and was within $within s" ($rise -le 0 -and $off -le $within) "$(($shown | ForEach-Object { $_[1] }) -join ' '); up $rise, off by $([Math]::Round($off, 1)) s"
        }
        $listed = @(Select-String -Path (Join-Path $Out "blaze.log") -Pattern "room \d+: the list shows (\d+)" -ErrorAction SilentlyContinue | ForEach-Object { [int]$_.Matches[0].Groups[1].Value })
        if ($listed) { Verdict "the room list counted the joiner too" (($listed | Measure-Object -Maximum).Maximum -ge 3) "$($listed -join ', ')" }
        # "sent" too: the closed game's held poll counts as an open game for a while.
        if ($ColdJoin) { Verdict "Join pressed with Player3's game closed: the game started after took it" (($joinAnswer -like "ok *") -and [bool]$plays) $joinAnswer }
        if ($SecondJoiner) {
            $plays4 = LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "Observer \[?@Player4.* plays in slot (\d+)"
            Verdict "Player4 took a position mid-match" ([bool]$plays4) $(if ($plays4) { "slot $($plays4.Groups[1].Value)" })
            Verdict "the two joiners play in different slots" ($plays -and $plays4 -and $plays.Groups[1].Value -ne $plays4.Groups[1].Value)
            if ($SecondJoiner -eq $JoinSeat -and $JoinSeat -ne "any") {
                $got = @(3, 4 | Where-Object { Blaze "player=@?Player$_ seat=$([regex]::Escape($JoinSeat)) slot=\d+: in play" })
                Verdict "exactly one joiner got $JoinSeat" ($got.Count -eq 1) "Player$($got -join ', Player')"
                Verdict "the other joiner chose again" ($reoffered[3] -or $reoffered[4])
            }
        }
        if ($ToEnd) {
            # The match's results (midmatch_results.rs): each joiner there at the end "came in" (a win
            # counts, a loss does not), a joiner who quit "left".
            $res = LogMatch (Join-Path $repo "out\online-test\blaze\blaze.log") "\[MidMatch\]\[INFO\]: game \d+: (\d+ (came in|left).*)"
            $line = if ($res) { $res.Groups[1].Value } else { "" }
            $cameIn = ([regex]::Matches($line, "came in")).Count
            $want = @(3, 4 | Where-Object { $copyList -contains $_ -and -not ($_ -eq 3 -and $quitDone) -and (Blaze "Observer \[?@Player$_.* plays in slot") }).Count
            Verdict "results: $want joiner(s) came in" ($cameIn -eq $want) $line
            if ($quitDone) { Verdict "results: the joiner who quit left" ($line -match "left") $line }
        }
        # The catch-up (x8 from the last faceoff) is hidden behind the join card, gone before the joiner plays.
        $p3log = foreach ($f in "nhllegacy_p3.1.log", "nhllegacy_p3.log") { $x = Join-Path $Out $f; if (Test-Path $x) { Get-Content $x } }
        $on = @($p3log | Select-String "\[join-card\] catch-up cover on").Count
        $off = @($p3log | Select-String "\[join-card\] catch-up cover off").Count
        # A killed joiner (-JoinerQuitAfter) may die with the cover on (a later catch-up, e.g. at a period start).
        Verdict "Player3's catch-up was covered, then shown live" ($on -ge 1 -and $off -ge $on - [int][bool]$quitDone) "$on on, $off off"
        $end = @(Select-String -Path (Join-Path $Out "nhllegacy_p[34]*.log") -Pattern "camera: the wrong end in play" -ErrorAction SilentlyContinue).Count
        # A pause menu a rig's moves open does not count: the log line is for the first 8 s only.
        $covered = @(Select-String -Path (Join-Path $Out "nhllegacy_p[34]*.log") -Pattern "a screen still covers this copy 8 s after" -ErrorAction SilentlyContinue).Count
        Verdict "no screen left open over a joiner's game" ($covered -eq 0) $(if ($covered) { "$covered time(s)" })
        Verdict "the joiners' cameras look from their own end" ($end -eq 0) $(if ($end) { "$end time(s)" })
        # Each copy counts an intermission's 30 s itself: a joiner still catching up must show what Player1 shows.
        $counts = foreach ($p in 1, 3, 4) {
            , @(Select-String -Path (Join-Path $Out "nhllegacy_p$p*.log") -Pattern "^\[(\S+ \S+?)\] .*Handle_UpdateCountdown :: sCnt = (\d+)" -ErrorAction SilentlyContinue |
                ForEach-Object { , @([datetime]$_.Matches[0].Groups[1].Value, [int]$_.Matches[0].Groups[2].Value) })
        }
        $apart = 0; $compared = 0
        foreach ($joiner in $counts[1], $counts[2]) {
            foreach ($c in $joiner) {
                $first = $counts[0] | Where-Object { $_[0] -le $c[0] -and ($c[0] - $_[0]).TotalSeconds -lt 1.5 } | Select-Object -Last 1
                if ($first) { $compared++; $apart = [Math]::Max($apart, [Math]::Abs($first[1] - $c[1])) }
            }
        }
        if ($compared) { Verdict "the joiners' pause countdown is the players'" ($apart -le 3) "within $apart s over $compared readings" }
        if ($JoinSeat -and $JoinSeat -ne "any" -and $SecondJoiner -ne $JoinSeat) {
            Verdict "Player3 got $JoinSeat" (Blaze "player=@?Player3 seat=$([regex]::Escape($JoinSeat)) slot=\d+: in play")
        }
    }
    if ("$Env" -notmatch "NHL_C1_TEST_RATING") {
        $ratings = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "our skater ratings differed" -ErrorAction SilentlyContinue)
        # -Churn: two goalies' three words whose human left, on a copy that just loads: set right before its first tick.
        if ($Churn) { $ratings = @($ratings | Where-Object { $_.Line -notmatch "\(skater:words\)( (18|38):3)+\s*$" }) }
        Verdict "every copy had the same skater ratings at each faceoff" ($ratings.Count -eq 0) $(if ($ratings) { $ratings[0].Line })
    }
    # A joiner a record off plays on until a CPU skater reacts to an input a tick late: caught here at once.
    $players = @{}
    Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "\[c1\] X (\d+), records up to it:(.*)" -ErrorAction SilentlyContinue |
        ForEach-Object { $players[$_.Matches[0].Groups[1].Value] = $_.Matches[0].Groups[2].Value.Trim() }
    $starts = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "\[join\] X (\d+), records up to it:(.*)" -ErrorAction SilentlyContinue)
    $off = @($starts | Where-Object { $players[$_.Matches[0].Groups[1].Value] -ne $_.Matches[0].Groups[2].Value.Trim() })
    if ($starts) { Verdict "every joiner started on the players' record X" ($off.Count -eq 0) $(if ($off) { "$($off[0].Line) / players:$($players[$off[0].Matches[0].Groups[1].Value])" } else { "$($starts.Count) join(s)" }) }
    if ($LateFirstInput) {
        # Each relay slot's first tick with an input of its own (k 1 is none): apart, or the run proves nothing.
        $first = @{}
        $log = Get-ChildItem (Join-Path $env:NHL_DEDICATED_TICKLOG "tick-*.jsonl") -ErrorAction SilentlyContinue | Select-Object -Last 1
        if ($log) {
            foreach ($line in [IO.File]::ReadLines($log.FullName)) {
                if ($line -notmatch '"k":"tick"') { continue }
                $t = $line | ConvertFrom-Json
                foreach ($entry in $t.e) { if ($entry.k -ne 1 -and -not $first.ContainsKey([int]$entry.s)) { $first[[int]$entry.s] = $t.n } }
                if ($first.Count -ge 2) { break }
            }
        }
        Verdict "the players' first inputs landed in different ticks" ($first.Count -ge 2 -and $first[0] -ne $first[1]) "slot 0 at $($first[0]), slot 1 at $($first[1])"
    }
    # The player each joiner brought: the same one, on the same record, in every copy that was there.
    $seated = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "\[pro\] record (\d+): (\d:\d:\S+) plays (team \d skater \d+ .+)$" -ErrorAction SilentlyContinue)
    if ($JoinSeat -and -not $JoinRefused) {
        $by = $seated | Group-Object { $_.Matches[0].Groups[2].Value }
        $apart = @($by | Where-Object { @($_.Group | ForEach-Object { $_.Matches[0].Groups[3].Value.Trim() } | Select-Object -Unique).Count -ne 1 })
        $none = @($seated | Where-Object { $_.Line -match "as he was" })
        Verdict "every copy seated the same player for each joiner" ($seated.Count -and -not $apart -and -not $none) $(if ($none) { $none[0].Line } elseif ($apart) { ($apart[0].Group | ForEach-Object { $_.Line }) -join " / " } else { ($by | ForEach-Object { "$($_.Name) on $($_.Count) copies" }) -join ", " })
        $late = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "\[pro\] skater \d+'s model is not in after" -ErrorAction SilentlyContinue)
        $built = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "\[pro\] skater \d+'s model rebuilt in (\d+) ms" -ErrorAction SilentlyContinue)
        Verdict "every copy rebuilt the joiners' models" ($built.Count -ge $seated.Count -and -not $late) "$($built.Count) of $($seated.Count), slowest $(($built | ForEach-Object { [int]$_.Matches[0].Groups[1].Value } | Measure-Object -Maximum).Maximum) ms"
    }
    # The build goes to the player the joiner controls: a goalie's always, a skater's in 3 on 3 (in 5 on 5 he gets his
    # position's first-line player back at a whistle). A team that starts goalie 19: -Env "NHL_TEST_TEAM_GOALIE==19".
    $other = @()
    foreach ($log in Get-ChildItem (Join-Path $Out "nhllegacy_p*.log") -ErrorAction SilentlyContinue) {
        $controls = -1
        foreach ($m in Select-String -Path $log.FullName -Pattern "the joiner's entry controls roster skater (\d+)|\[pro\] record \d+: \d:(\d):(\S+) plays team \d skater (\d+)") {
            $g = $m.Matches[0].Groups
            if ($g[1].Success) { $controls = [int]$g[1].Value }
            elseif (($g[2].Value -eq "5" -or $ThreeOnThree -or $ArcadeThrees) -and [int]$g[4].Value -ne $controls) { $other += "$($log.Name): $($g[3].Value) controls $controls, his build is on $($g[4].Value)" }
        }
    }
    if ($seated.Count) { Verdict "every goalie and 3 on 3 joiner plays with their own build" (-not $other) ($other -join "; ") }
    # A joiner that cannot find X waits for the next faceoff, over and over (run e1 2026-12-21: four minutes).
    $missed = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "\[join\] no X for checkpoint" -ErrorAction SilentlyContinue)
    if ($JoinSeat) { Verdict "every joiner found its first faceoff" ($missed.Count -eq 0) $(if ($missed) { "$($missed.Count) missed; $($missed[0].Line.Substring(0, 160))" }) }
    # Two players' copies may still differ by a few ticks when they first agree, at the opening faceoff.
    $opening = Select-String -Path (Join-Path $Out "nhllegacy_p1*.log") -Pattern "captured: X (\d+) " -ErrorAction SilentlyContinue |
        Sort-Object { [int]$_.Matches[0].Groups[1].Value } | Select-Object -First 1
    $random = @(Select-String -Path (Join-Path $Out "nhllegacy_p*.log") -Pattern "our random tick count" -ErrorAction SilentlyContinue |
        Where-Object { -not $opening -or $_.Line -notmatch "checkpoint X $($opening.Matches[0].Groups[1].Value):" })
    Verdict "every copy drew the same random numbers at each faceoff" ($random.Count -eq 0) $(if ($random) { $random[0].Line })
    Verdict "run completed" $ok
    Say "stopped; results in $Out"
    $pass = @($verdicts | Where-Object { $_ -like "FAIL*" }).Count -eq 0
    Add-Content -Path $summary -Value (@("", "result: $(if ($pass) { 'PASS' } else { 'FAIL' }) in $([int]$clock.Elapsed.TotalSeconds) s") + $verdicts)
}
if (-not $ok) { exit 1 }
