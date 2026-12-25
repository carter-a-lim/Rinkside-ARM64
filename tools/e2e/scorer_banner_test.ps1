# EASHL scorer banner, end to end offline (online/client/match/scorer_banner.h, online/client/ui/nhl_scorer_banner.cpp):
# a CPU-vs-CPU Play Now match (bench_playnow.ps1 -Classic) with NHL_SCORER_BANNER_ANYMODE=1, so
# every goal's scorer gets a banner. The banner comes from the game's goal handler the moment the
# puck goes in; the run waits for its "[scorer-banner] goal:" line, then captures the game window
# (the banner is the overlay's, which the pad's "shot" leaves out) while the banner is up. With
# NHL_HUD_TEXT_LOG=1 the game's own goal pop-up ("NAME (N)", seconds later) is in the log too: each
# banner must come before it. (Offline there are no gamertags: the banner names "PLAYER <n>".)
#
# Usage (from the repo root):
#   powershell -ExecutionPolicy Bypass -File tools\e2e\scorer_banner_test.ps1 -GameRoot <game> [-Exe <build>]
#   -Goals <n>     goals to wait for (default 2: a second goal checks one banner per goal)
#   -Seconds <n>   seconds of play at most (default 480)
#   -PadSide Away|Home  the scripted pad controls a player on that team (idle)
#   -EmptyNets     both goalies pulled at every puck drop (NHL_TEST_EMPTY_NETS=1): goals within a minute
#   -RequireOffScorerShot  fail unless a celebration shot on another player (the beaten goalie) was seen
#                  (leave -EmptyNets off: with no goalie there is no goalie shot)
#   -ForceGoals    the test makes the goals (NHL_TEST_EVENTS, shared/diagnostics/test_events.h): home at live tick 300, away at 1500,
#                  home at 2700, with the goalies in net, instead of waiting for the CPUs to score
#
#   -CamHold <s>   the goal camera's hold (online/client/match/goal_camera.h, NHL_GOAL_CAM_HOLD; default 2.8). 0: off,
#                  the summary then gives the game's own times to compare with
#
#   -CardOff       goal_cards=0 (F1 > Graphics > Goal cards off): the goals are detected, no card is drawn
#
# Output: out\e2e\scorer-banner\ summary.txt ("result: PASS" / "result: FAIL: ..."), banner_<n>_<t>.png,
# the run's log. PASS: each goal was detected once and published a banner (the "[scorer-banner] ...
# scored" line) at least 1 s before the game's own goal pop-up; the capture shows the card's yellow
# GOAL tab where its "[scorer-banner] card at" line says the card is; and at least one card was over
# its scorer (that line's "over the scorer at X,Y": centred on X, its bottom just above Y). A celebration
# shot on another player ("cut-in ... another player's shot": the beaten goalie) must hide the card: its place line
# says "shot on another player, hidden" and a capture taken in that shot has no yellow tab.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\vk\nhllegacy.exe",
    [int]$Goals = 2,
    [int]$Seconds = 480,
    [string]$ExtraEnv = "",  # more k=v,... for the game
    [ValidateSet("", "Away", "Home")][string]$PadSide = "",  # the pad on a team (it stays idle)
    [switch]$EmptyNets,      # NHL_TEST_EMPTY_NETS=1: both goalies pulled at every puck drop, goals come fast
    [switch]$RequireOffScorerShot,  # fail unless a shot on another player (the goalie) hid the card
    [switch]$ForceGoals,     # NHL_TEST_EVENTS goals at fixed ticks
    [switch]$CardOff,        # Goal cards off: no card may show
    [double]$CamHold = 2.8   # NHL_GOAL_CAM_HOLD: the gameplay camera's hold; 0 leaves the game's own timing
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$out = Join-Path $repo "out\e2e\scorer-banner"
Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $out | Out-Null
$summary = Join-Path $out "summary.txt"
function Say([string]$s) { $line = "[scorer-banner] $s"; Write-Host $line; Add-Content $summary $line }

if (Get-Process nhllegacy -ErrorAction SilentlyContinue) { Say "result: FAIL: a game copy is already running"; exit 1 }

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class SbWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[SbWin]::SetProcessDPIAware() | Out-Null
function WindowShot([string]$path) {
    $p = Get-Process nhllegacy -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return $false }
    $p.Refresh(); $h = $p.MainWindowHandle
    $r = New-Object SbWin+RECT
    if ($h -eq 0 -or -not [SbWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { return $false }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [SbWin]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save($path); $bmp.Dispose()
    return $true
}
# The card's yellow "GOAL" tab (F5C518) can be anywhere (it rides above the scorer): count its
# pixels over the whole frame, and keep where they are ($script:TabBox: left, top, right, bottom).
function BannerPixels([string]$path) {
    $bmp = [Drawing.Bitmap]::FromFile($path)
    try {
        $n = 0; $l = [int]::MaxValue; $t = [int]::MaxValue; $r = -1; $b = -1
        for ($y = 0; $y -lt $bmp.Height; $y += 2) {
            for ($x = 0; $x -lt $bmp.Width; $x += 2) {
                $c = $bmp.GetPixel($x, $y)
                if ($c.R -gt 215 -and $c.G -gt 170 -and $c.G -lt 215 -and $c.B -lt 70) {
                    $n++
                    if ($x -lt $l) { $l = $x }; if ($x -gt $r) { $r = $x }; if ($y -lt $t) { $t = $y }; if ($y -gt $b) { $b = $y }
                }
            }
        }
        $script:TabBox = @($l, $t, $r, $b)
        return $n
    } finally { $bmp.Dispose() }
}
# Yellow tab pixels inside a rectangle (where the game logged the card), every pixel.
function TabPixelsIn([string]$path, [int]$x0, [int]$y0, [int]$x1, [int]$y1) {
    $bmp = [Drawing.Bitmap]::FromFile($path)
    try {
        $n = 0
        for ($y = [Math]::Max(0, $y0); $y -lt [Math]::Min($bmp.Height, $y1); $y++) {
            for ($x = [Math]::Max(0, $x0); $x -lt [Math]::Min($bmp.Width, $x1); $x++) {
                $c = $bmp.GetPixel($x, $y)
                if ($c.R -gt 215 -and $c.G -gt 170 -and $c.G -lt 215 -and $c.B -lt 70) { $n++ }
            }
        }
        return $n
    } finally { $bmp.Dispose() }
}

# The game reads its settings beside the exe; the caller's come back at the end of the run.
$ini = Join-Path (Split-Path (Resolve-Path $Exe)) "nhl_enhancements.ini"
$iniBefore = if (Test-Path $ini) { [IO.File]::ReadAllText($ini) } else { "" }
$iniRun = @($iniBefore -split "`r?`n" | Where-Object { $_ -and $_ -notmatch "^goal_cards=" }) + "goal_cards=$(if ($CardOff) { 0 } else { 1 })"
[IO.File]::WriteAllText($ini, ($iniRun -join "`n") + "`n")

$tag = "scorer-banner"
$benchDir = Join-Path $repo "out\bench\$tag"
$log = Join-Path $benchDir "bench.log"
$captureTimes = @{}   # capture name -> when it was taken (the game log's clock is this PC's)
# A log left by an earlier run would read as this run's goals.
Remove-Item -Recurse -Force $benchDir -ErrorAction SilentlyContinue
Say "start: $(Get-Date -Format s), exe $Exe"
$bench = Start-Process powershell -PassThru -WindowStyle Hidden -ArgumentList (@(
    "-ExecutionPolicy", "Bypass", "-File", (Join-Path $repo "tools\e2e\bench_playnow.ps1"),
    "-GameRoot", $GameRoot, "-Exe", $Exe, "-Classic", "-Seconds", $Seconds, "-FpsCap", "60", "-Tag", $tag,
    "-Env", "NHL_SCORER_BANNER_ANYMODE=1,NHL_HUD_TEXT_LOG=1,NHL_GOAL_CAM_HOLD_ANYMODE=1,NHL_GOAL_CAM_HOLD=$CamHold$(if ($EmptyNets) { ',NHL_TEST_EMPTY_NETS=1' })$(if ($ForceGoals) { ',NHL_TEST_EVENTS=300:goal:home;1500:goal:away;2700:goal:home' })$(if ($ExtraEnv) { ",$ExtraEnv" })") + $(if ($PadSide) { @("-PadSide", $PadSide) } else { @() }))

$seen = 0; $fail = $null; $deadline = (Get-Date).AddSeconds($Seconds + 300)
$noBanner = Join-Path $out "no_banner.png"; $haveControl = $false; $controlPixels = [int]::MaxValue; $nextControl = Get-Date
while ($seen -lt $Goals -and (Get-Date) -lt $deadline -and -not $bench.HasExited) {
    Start-Sleep -Milliseconds 400
    if (-not (Test-Path $log)) { continue }
    $lines = @(Select-String -Path $log -Pattern "\[scorer-banner\] goal:" | ForEach-Object Line)
    # A control frame in play, before any goal: the banner region with no banner.
    # Several, every 10 s, keeping the darkest (a dark scene would read as a banner).
    if ($lines.Count -eq 0 -and (Get-Date) -ge $nextControl -and (Select-String -Path $log -Pattern "\[dev-pad\] mark ingame" -Quiet)) {
        $nextControl = (Get-Date).AddSeconds(10)
        $try = Join-Path $out "no_banner_try.png"
        if (WindowShot $try) {
            $px = BannerPixels $try
            if ($px -lt $controlPixels) { $controlPixels = $px; Copy-Item $try $noBanner -Force; $haveControl = $true }
            Remove-Item $try -ErrorAction SilentlyContinue
        }
    }
    if ($lines.Count -le $seen) { continue }
    $seen = $lines.Count
    Say "goal $seen detected: $($lines[$seen - 1] -replace '^.*\[scorer-banner\] ', '')"
    # In play, through the goal camera's hold and the celebration shots (the card follows the scorer
    # into each cut). Times are from the goal's log line; the pixels are counted afterwards.
    $goalTime = [datetime]::ParseExact($lines[$seen - 1].Substring(1, 23), "yyyy-MM-dd HH:mm:ss.fff", $null)
    $taken = @()
    foreach ($t in 1.2, 2.0, 2.7, 3.2, 4.0, 5.0, 5.8, 6.6, 7.6, 8.8) {
        $left = [int](($goalTime.AddSeconds($t) - (Get-Date)).TotalMilliseconds)
        if ($left -lt -300) { continue }
        if ($left -gt 0) { Start-Sleep -Milliseconds $left }
        $name = "banner_{0}_{1}s" -f $seen, $t
        $shot = Join-Path $out "$name.png"
        $captureTimes[$name] = Get-Date
        if (WindowShot $shot) { $taken += $shot }
    }
    foreach ($shot in $taken) { Say ("  capture {0}: {1} banner-panel pixels" -f (Split-Path $shot -Leaf), (BannerPixels $shot)) }
}
# The last goal's pop-up comes seconds after its banner: wait for it.
$popupWait = (Get-Date).AddSeconds(20)
while ((Get-Date) -lt $popupWait -and -not $bench.HasExited -and (Test-Path $log) -and
       @(Select-String -Path $log -Pattern "\[hud-text\] '[^']+ \(\d+\)' .* font (2[89]|[3-9]\d)" | ForEach-Object Line).Count -lt $seen) {
    Start-Sleep -Milliseconds 500
}
Get-Process nhllegacy -ErrorAction SilentlyContinue | Stop-Process -Force
if (-not $bench.HasExited) { Stop-Process -Id $bench.Id -Force -ErrorAction SilentlyContinue }
if (Test-Path $log) { Copy-Item $log (Join-Path $out "game.log") }
[IO.File]::WriteAllText($ini, $iniBefore)

$goalLines = @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[scorer-banner\] goal:" -ErrorAction SilentlyContinue)
$published = @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[scorer-banner\] .* scored \(goal" -ErrorAction SilentlyContinue)
$control = if ($haveControl) { BannerPixels $noBanner } else { -1 }
# Each banner against the game's pop-up: the banner first.
function LogTime([string]$line) { [datetime]::ParseExact($line.Substring(1, 23), "yyyy-MM-dd HH:mm:ss.fff", $null) }
$popups = @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[hud-text\] '([^']+) \(\d+\)' .* font (2[89]|[3-9]\d)" -ErrorAction SilentlyContinue)
$timing = $null
foreach ($g in $goalLines) {
    $at = LogTime $g.Line
    $popup = $popups | Where-Object { (LogTime $_.Line) -gt $at } | Select-Object -First 1
    if (-not $popup) { $timing = "no game pop-up after the banner at $at"; continue }
    $lead = ((LogTime $popup.Line) - $at).TotalSeconds
    Say ("banner {0:N1} s before the game's pop-up ({1})" -f $lead, $popup.Matches[0].Groups[1].Value)
    if ($lead -lt 1.0) { $timing = "a banner came only $lead s before the pop-up" }
}
# The goal camera: from the goal to the first celebration shot on screen. The game makes that shot ("cut-in"
# lines) about 1.3 s after the goal; the hold keeps the gameplay camera until the first shot that starts
# $CamHold s after it or later, at most 0.8 s more. The card must be readable at least for the hold (later shots may be on others, where it hides).
$camera = $null
$starts = @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[goal-camera\] hold start" | ForEach-Object Line)
$ends = @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[goal-camera\] hold end: (.*) ([\d.]+) s after the goal, held ([\d.]+) s" -ErrorAction SilentlyContinue)
$cuts = @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[scorer-banner\] cut-in \d+ ([\d.]+) s after the goal" -ErrorAction SilentlyContinue)
foreach ($g in $goalLines) {
    $at = LogTime $g.Line
    $first = $cuts | Where-Object { (LogTime $_.Line) -gt $at } | Select-Object -First 1
    $end = $ends | Where-Object { (LogTime $_.Line) -gt $at -and ((LogTime $_.Line) - $at).TotalSeconds -lt 8 } | Select-Object -First 1
    $made = if ($first) { [double]$first.Matches[0].Groups[1].Value } else { $null }
    if ($CamHold -le 0) { Say ("goal camera off: the first celebration shot {0} s after the goal" -f $made); if ($end) { $camera = "a hold ran with the goal camera off" }; continue }
    if (-not $end) { $camera = "no goal camera hold after the goal at $at"; continue }
    $shown = [double]$end.Matches[0].Groups[2].Value; $why = $end.Matches[0].Groups[1].Value
    Say ("goal camera: the game's first shot came {0} s after the goal, on screen at {1} s ({2})" -f $made, $shown, $why)
    if ($why -match "next celebration shot|time is up" -and ($shown -lt $CamHold -or $shown -gt $CamHold + 1.1)) { $camera = "the celebration shot came on screen $shown s after the goal, hold $CamHold s" }
}
foreach ($g in @(Select-String -Path (Join-Path $out "game.log") -Pattern "\[scorer-banner\] card gone ([\d.]+) s after it came, on screen for ([\d.]+) s")) {
    Say "$($g.Matches[0].Value -replace '^\[scorer-banner\] ', '')"
    if ([double]$g.Matches[0].Groups[1].Value -lt 9 -and [double]$g.Matches[0].Groups[2].Value -lt $CamHold) { $camera = "a card was readable for only $($g.Matches[0].Groups[2].Value) s" }
}
# 50 pixels of the tab in a 1280x720 window; the card scales with the window.
$few = 50
$any = Get-ChildItem $out -Filter "banner_*s.png" | Select-Object -First 1
if ($any) { $bmp = [Drawing.Bitmap]::FromFile($any.FullName); $few = [Math]::Min(50, 50 * $bmp.Width * $bmp.Height / (1280 * 720)); $bmp.Dispose() }
$best = (Get-ChildItem $out -Filter "banner_*s.png" | ForEach-Object { BannerPixels $_.FullName } | Measure-Object -Maximum).Maximum
Say "goals detected $($goalLines.Count), banners published $($published.Count), banner pixels best $best vs control $control"
# The card rides above the scorer: each logged place ("card at x y ... over the scorer at px,py",
# 1 s in and 0.5 s into each camera cut) must sit just above the scorer's point, and each capture
# must hold the yellow tab where the last place logged before it says.
$gameLog = Join-Path $out "game.log"
$cards = @(Select-String -Path $gameLog -Pattern "\[scorer-banner\] card at x (-?\d+) y (-?\d+) w (\d+) h (\d+) of (\d+)x(\d+), (.*)$" -ErrorAction SilentlyContinue)
$placement = $null; $tracked = 0; $cutPlaced = 0
for ($i = 0; $i -lt $cards.Count; $i++) {
    $g = $cards[$i].Matches[0].Groups
    $cx = [int]$g[1].Value; $cy = [int]$g[2].Value; $cw = [int]$g[3].Value; $ch = [int]$g[4].Value; $sh = [double]$g[6].Value / 1080
    $where = $g[7].Value
    Say "card $($i + 1): x $cx y $cy (${cw}x$ch), $where"
    if ($where -match "over the scorer at (-?\d+),(-?\d+)") {
        $tracked++
        $px = [int]$Matches[1]; $py = [int]$Matches[2]
        if ($where -match "cut [1-9]") { $cutPlaced++ }
        # Clamped to the screen edge it may slide sideways; otherwise centred on him, bottom just above.
        # (A close-up can put the head near the top: the card then stops at the top margin, 12 px at 1080p.)
        $atTop = $cy -le [Math]::Ceiling(13 * $sh)
        if ([Math]::Abs(($cx + $cw / 2) - $px) -gt $cw / 2 -or (-not $atTop -and ($py -lt $cy -or $py - ($cy + $ch) -gt 40 * $sh))) {
            $placement = "card $($i + 1) at $cx,$cy is not right above the scorer's point $px,$py"
        }
    }
}
$tabChecked = 0
# Cut-ins held off the screen move nothing; the goal camera's end does ("shot on screen").
$shotPattern = "\[scorer-banner\] (cut-in \d.*(follows the scorer|card hides)|shot on screen)"
$cutTimes = @(Select-String -Path $gameLog -Pattern $shotPattern -ErrorAction SilentlyContinue | ForEach-Object { LogTime $_.Line })
$cardTimes = @($cards | ForEach-Object { [datetime]::ParseExact(($_.Line -replace '^\[([^\]]+)\].*', '$1'), "yyyy-MM-dd HH:mm:ss.fff", $null) })
foreach ($name in ($captureTimes.Keys | Sort-Object)) {
    $shot = Join-Path $out "$name.png"
    $tm = $captureTimes[$name]
    # The last place logged before the capture, and only within 1.5 s of it, says where the card is.
    $before = $null; $tc = $null
    for ($k = 0; $k -lt $cards.Count; $k++) { if ($cardTimes[$k] -le $tm) { $before = $cards[$k]; $tc = $cardTimes[$k] } }
    if (-not (Test-Path $shot) -or -not $before -or ($tm - $tc).TotalSeconds -gt 1.5 -or $before.Line -match "hidden") { continue }
    # In the goal camera's hold the view turns to the scorer and the card moves with it: only a capture right after its place line.
    if ($CamHold -gt 0 -and $before.Line -match "cut 0\)" -and ($tm - $tc).TotalSeconds -gt 0.5) { continue }
    # The card can fade from 5.75 s after its goal: later captures say nothing.
    $goalAt = $goalLines | ForEach-Object { LogTime $_.Line } | Where-Object { $_ -le $tm } | Select-Object -Last 1
    if ($goalAt -and ($tm - $goalAt).TotalSeconds -gt 5.5) { continue }
    # A camera cut between the place line and the capture moved (or hid) the card.
    if ($cutTimes | Where-Object { $_ -gt $tc -and $_ -le $tm }) { continue }
    $g = $before.Matches[0].Groups
    $cx = [int]$g[1].Value; $cy = [int]$g[2].Value; $sh = [double]$g[6].Value / 1080
    # The capture is the client area at the size the overlay saw; the tab is the card's top-left 80x22.
    # It follows the scorer between its logged place and the capture (up to 1.5 s): its tab within 200 x 60 px (1080p) of it.
    $inTab = TabPixelsIn $shot ($cx - [int](200 * $sh)) ($cy - [int](60 * $sh)) ($cx + [int](280 * $sh)) ($cy + [int](82 * $sh))
    Say ("  {0}: yellow tab pixels where the card was logged ({1},{2}): {3}" -f $name, $cx, $cy, $inTab)
    $tabChecked++
    if ($inTab -lt 40 * $sh * $sh) { $placement = "${name}: no yellow tab where the card was logged ($inTab pixels)" }
}
# Shots on another player (the beaten goalie): the next place line hides the card, and a capture in that shot shows no tab.
$offCuts = @(Select-String -Path $gameLog -Pattern "\[scorer-banner\] (cut-in|shot on screen) .* another player's shot" -ErrorAction SilentlyContinue)
$offHidden = 0; $offShots = 0
foreach ($oc in $offCuts) {
    Say "off-scorer $($oc.Line -replace '^.*\[scorer-banner\] ', '')"
    $to = LogTime $oc.Line
    $next = $null; for ($k = 0; $k -lt $cards.Count; $k++) { if ($cardTimes[$k] -gt $to) { if (($cardTimes[$k] - $to).TotalSeconds -le 1.0) { $next = $cards[$k] }; break } }
    if (-not $next) { continue }  # the card ran out before it logged its place in that shot
    if ($next.Line -notmatch "shot on another player, hidden") { $placement = "a shot on another player did not hide the card: $($next.Line -replace '^.*\] card at', 'card at')"; continue }
    $offHidden++
    # Captures 0.4 s or more into that shot and before the next cut-in (the fade takes 0.15 s).
    $after = @(Select-String -Path $gameLog -Pattern $shotPattern | Where-Object { (LogTime $_.Line) -gt $to } | Select-Object -First 1)
    $end = if ($after) { LogTime $after[0].Line } else { $to.AddSeconds(3) }
    foreach ($name in ($captureTimes.Keys | Sort-Object)) {
        $tm = $captureTimes[$name]; $shot = Join-Path $out "$name.png"
        if ($tm -lt $to.AddMilliseconds(400) -or $tm -ge $end.AddMilliseconds(-100) -or -not (Test-Path $shot)) { continue }
        # A card still drawn would sit where that place line says (hidden, it stops following): its tab is the top-left 80x22.
        $ng = $next.Matches[0].Groups; $nx = [int]$ng[1].Value; $ny = [int]$ng[2].Value; $nsh = [double]$ng[6].Value / 1080
        $px = TabPixelsIn $shot ($nx - [int](10 * $nsh)) ($ny - [int](6 * $nsh)) ($nx + [int](100 * $nsh)) ($ny + [int](30 * $nsh)); $offShots++
        Say ("  {0}: in the shot on another player, {1} yellow tab pixels where a card would be ({2},{3})" -f $name, $px, $nx, $ny)
        if ($px -ge 40 * $nsh * $nsh) { $placement = "${name}: the card shows in a shot on another player ($px tab pixels)" }
    }
}
Say "places logged $($cards.Count), over the scorer $tracked, in camera cuts $cutPlaced, captures checked $tabChecked, shots on another player $($offCuts.Count) (hidden $offHidden, captured $offShots)"
if ($goalLines.Count -lt $Goals) { $fail = "only $($goalLines.Count) of $Goals goals detected in $Seconds s" }
elseif ($published.Count -lt $goalLines.Count) { $fail = "a detected goal published no banner" }
elseif ($CardOff) {
    $off = @(Select-String -Path $gameLog -Pattern "\[scorer-banner\] no card: goal cards are off").Count
    if ($cards.Count -gt 0) { $fail = "goal cards are off but $($cards.Count) cards were drawn" }
    elseif ($off -lt $published.Count) { $fail = "only $off of $($published.Count) goals went by without a card" }
    # The captures are for the eye: the boards' yellow strip has the card's colour.
}
elseif ($timing) { $fail = $timing }
elseif ($camera) { $fail = $camera }
elseif ($control -ge 0 -and $best -le $control * 2 + $few) { $fail = "the captures show no banner (pixels $best vs $control)" }
elseif ($cards.Count -lt $published.Count) { $fail = "only $($cards.Count) of $($published.Count) cards logged their place" }
elseif ($tracked -eq 0) { $fail = "no card found its scorer on screen (head projection / indicator table)" }
elseif ($tabChecked -eq 0) { $fail = "no capture could be matched to a logged card place" }
elseif ($placement) { $fail = $placement }
elseif ($RequireOffScorerShot -and $offCuts.Count -eq 0) { $fail = "no celebration shot on another player (the goalie) came in $($goalLines.Count) goals" }
if ($fail) { Say "result: FAIL: $fail"; exit 1 }
Say "result: PASS"
