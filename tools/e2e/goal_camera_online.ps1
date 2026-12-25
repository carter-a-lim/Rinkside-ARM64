# E2E: the goal camera's hold (online/client/match/goal_camera.h) in a two-copy online Team Play match.
#
# otp_match.ps1 on the local servers with forced goals (NHL_TEST_EVENTS, shared/diagnostics/test_events.h); the scorer
# card is on for CPU scorers too (NHL_SCORER_BANNER_ANYMODE). By default
# Player1 plays with the hold and Player2 without it: the hold only changes what a copy shows, so the
# two must still simulate the same match. Both windows are captured through each celebration.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\goal_camera_online.ps1 -GameRoot <game> [-Out <dir>] [-Exe <build>]
#   -Hold1 / -Hold2 <s>  NHL_GOAL_CAM_HOLD for Player1 / Player2 (default 2.8 and 0: off)
#   -Events <list>       NHL_TEST_EVENTS (default: four goals; the goalie can stop one, so two must count)
#   -Seconds <n>         seconds of play (default 110)
#   -SkipAt <s>          both players press A this long after each goal (a skipped celebration)
#   -Celebrate           two human centres, goals by whichever has the puck (goal:user; the pads shoot it), and after each both
#                        press right stick up, then ride the stick (LT): the same celebration of his own on both copies
#
# Output: <Out>\summary.txt (PASS/FAIL per check), goal<n>_p<N>_<t>s.png (the windows, t seconds after the
# goal), match\ (otp_match's run: logs, digests).
# PASS: every goal on the same tick on both copies; a copy with the hold shows its first celebration shot
# between the hold and 1.1 s more after the goal (a skip may end it sooner), one without it never holds;
# otp_match found the copies' digests identical and no copy out of step.
param(
    [string]$Out = "out\e2e\goal-camera",
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [double]$Hold1 = 2.8,
    [double]$Hold2 = 0,
    [string]$Events = "120:goal:home;450:goal:away;800:goal:home;1200:goal:away",
    [int]$Seconds = 110,
    [double]$SkipAt = -1,
    [switch]$Celebrate
)
if ($Celebrate -and -not $PSBoundParameters.ContainsKey("Events")) { $Events = "120:goal:user;450:goal:user;800:goal:user;1200:goal:user" }
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $repo $Out }
Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $Out | Out-Null
$summary = Join-Path $Out "summary.txt"
$failed = 0
function Say([string]$s) { $line = "[goal-camera] $s"; Write-Host $line; Add-Content $summary $line }
function Check([bool]$ok, [string]$what) { if (-not $ok) { $script:failed++ }; Say "$(if ($ok) { 'PASS' } else { 'FAIL' }): $what" }
if (Get-Process nhllegacy -ErrorAction SilentlyContinue) { throw "a game is running: close it first" }

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class GcWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[GcWin]::SetProcessDPIAware() | Out-Null
function Capture($h, [string]$path) {
    $r = New-Object GcWin+RECT
    if (-not $h -or -not [GcWin]::GetClientRect($h, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [GcWin]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save($path); $bmp.Dispose()
}
function LogTime([string]$line) { [datetime]::ParseExact($line.Substring(1, 23), "yyyy-MM-dd HH:mm:ss.fff", $null) }
function Lines([string]$log, [string]$pattern) { @(Select-String -Path $log -Pattern $pattern -ErrorAction SilentlyContinue) }

$env:NHL_TEST_LIGHT = "1"
$env:NHL_TEST_P1_ENV = "NHL_GOAL_CAM_HOLD=$Hold1"
$env:NHL_TEST_P2_ENV = "NHL_GOAL_CAM_HOLD=$Hold2"
$match = Join-Path $Out "match"
# Defence: an idle human centre wins the faceoff and stands with the puck, and a carried puck takes no test shot.
$run = Start-Process powershell -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $Out "otp_match.txt") -ArgumentList @(
    "-ExecutionPolicy", "Bypass", "-File", "`"$(Join-Path $PSScriptRoot 'otp_match.ps1')`"", "-Out", "`"$match`"", "-Exe", "`"$Exe`"",
    "-GameRoot", "`"$GameRoot`"", "-Seconds", $Seconds, "-Budget", "420", "-Picks", $(if ($Celebrate) { "C,C" } else { "LD,LD" }), "-Lock", "`"$(& "$PSScriptRoot\rig\default_lock.ps1")`"", "-Env", "NHL_PROBE=1,NHL_SCORER_BANNER_ANYMODE=1,NHL_TEST_EVENTS=$Events")
$null = $run.Handle
function Pads([string[]]$lines) { foreach ($n in 1, 2) { [IO.File]::AppendAllText((Join-Path $repo "out\online-local\p$n\pad.txt"), ($lines -join "`r`n") + "`r`n") } }
$carried = 0
$live = @{}; foreach ($n in 1, 2) { $live[$n] = Join-Path $repo "out\online-local\p$n\nhllegacy_p$n.log" }
$since = Get-Date; $seen = 0
$goalPattern = "\[scorer-banner\] goal: player"
while (-not $run.HasExited) {
    Start-Sleep -Milliseconds 100
    if (-not (Test-Path $live[1]) -or (Get-Item $live[1]).LastWriteTime -lt $since) { continue }
    if ($Celebrate) {
        $has = @(Lines $live[1] "has the puck: he scores" | Where-Object { (LogTime $_.Line) -gt $since }).Count
        if ($has -gt $carried) { $carried = $has; Pads "RY -32000 250", "RY 32000 150" }   # a carried puck takes no test shot
    }
    $goals = @(Lines $live[1] $goalPattern | Where-Object { (LogTime $_.Line) -gt $since })
    if ($goals.Count -le $seen) { continue }
    $seen = $goals.Count; $at = LogTime $goals[$seen - 1].Line
    if ($Celebrate) { Pads "RY 32000 1500", "LT 1200" }
    $h = @{}
    foreach ($p in Get-CimInstance Win32_Process -Filter "Name='nhllegacy.exe'") {
        if ($p.CommandLine -match "online-local\\p(\d)\\user") { $h[[int]$Matches[1]] = (Get-Process -Id $p.ProcessId).MainWindowHandle }
    }
    $skipped = $false
    foreach ($t in 0.8, 1.6, 2.4, 3.2, 3.8, 4.6, 5.4, 6.2, 7.0, 8.0, 9.5) {
        if ($SkipAt -ge 0 -and -not $skipped -and $t -gt $SkipAt) {
            $skipped = $true
            $wait = ($at.AddSeconds($SkipAt) - (Get-Date)).TotalMilliseconds; if ($wait -gt 0) { Start-Sleep -Milliseconds $wait }
            foreach ($n in 1, 2) { [IO.File]::AppendAllText((Join-Path $repo "out\online-local\p$n\pad.txt"), "A`r`n") }
        }
        $wait = ($at.AddSeconds($t) - (Get-Date)).TotalMilliseconds
        if ($wait -lt -300) { continue }
        if ($wait -gt 0) { Start-Sleep -Milliseconds $wait }
        foreach ($n in 1, 2) { Capture $h[$n] (Join-Path $Out "goal${seen}_p${n}_${t}s.png") }
    }
}
Remove-Item Env:NHL_TEST_P1_ENV, Env:NHL_TEST_P2_ENV

$wanted = [Math]::Min(2, @($Events -split "[;,]" | Where-Object { $_ -match ":goal:" }).Count)
$ticks = @{}
foreach ($n in 1, 2) {
    $hold = if ($n -eq 1) { $Hold1 } else { $Hold2 }
    $log = Join-Path $match "nhllegacy_p$n.log"
    $goals = Lines $log $goalPattern
    $ticks[$n] = (Lines $log "\[test-events\] tick (\d+): goal by \w+ counted" | ForEach-Object { $_.Matches[0].Groups[1].Value }) -join ","
    Check ($goals.Count -ge $wanted) "Player${n}: $($goals.Count) of $wanted goals"
    $starts = Lines $log "\[goal-camera\] hold start"
    $ends = Lines $log "\[goal-camera\] hold end: (.*) ([\d.]+) s after the goal, held ([\d.]+) s"
    # The match can be stopped in the middle of the last goal's hold: that one has no end to find.
    $last = Get-Content $log -Tail 20 | Where-Object { $_ -match "^\[\d{4}-" } | Select-Object -Last 1
    if ($last -and $starts.Count -eq $ends.Count + 1 -and ((LogTime $last) - (LogTime $starts[-1].Line)).TotalSeconds -lt $hold + 0.3) {
        Say "  Player${n}: the match was stopped during the last hold"
        $starts = @($starts | Select-Object -First $ends.Count)
    }
    foreach ($e in $starts + $ends | Sort-Object LineNumber) { Say "  Player${n} $($e.Line -replace '^.*\[goal-camera\] ', '')" }
    foreach ($e in Lines $log "\[scorer-banner\] (cut-in \d|shot on screen|card gone|celebration over)") { Say "  Player${n} $($e.Line -replace '^.*\[scorer-banner\] ', '')" }
    if ($hold -le 0) { Check ($starts.Count -eq 0) "Player${n}: no hold with it off"; continue }
    Check ($starts.Count -ge $wanted -and $ends.Count -eq $starts.Count) "Player${n}: $($starts.Count) holds started, $($ends.Count) ended"
    # Forced goals are all in play: each has its hold.
    $none = Lines $log "\[goal-camera\] no hold: (.*)"
    Check ($none.Count -eq 0) "Player${n}: no goal without its hold $(($none | ForEach-Object { $_.Matches[0].Groups[1].Value }) -join '; ')"
    foreach ($e in $ends) {
        $why = $e.Matches[0].Groups[1].Value; $shown = [double]$e.Matches[0].Groups[2].Value
        if ($why -match "next celebration shot|time is up") { Check ($shown -ge $hold -and $shown -le $hold + 1.1) "Player${n}: first celebration shot on screen $shown s after the goal (hold $hold s)" }
        else { Check ($SkipAt -ge 0) "Player${n}: hold ended at $shown s: $why" }
    }
}
if ($Celebrate) {
    # The rows of the state log that both copies hold in common: the skater, his state and his animation at a tick after the goal.
    $rows = @{}
    foreach ($n in 1, 2) { $rows[$n] = @(Lines (Join-Path $match "nhllegacy_p$n.log") "\[test-events\] (goal \+\d+ ticks: controller -?\d+'s player \d+: state \d+ action \d+ anim \d+)" | ForEach-Object { $_.Matches[0].Groups[1].Value }) }
    $own = @($rows[1] | Where-Object { $_ -match "anim 5[4-9]$" })
    foreach ($r in $own) { Say "  $r" }
    Check ($own.Count -gt 0) "a player's own celebration online"
    $common = [Math]::Min($rows[1].Count, $rows[2].Count)   # one copy can be stopped a moment before the other
    Check ($common -gt 0 -and (($rows[1] | Select-Object -First $common) -join "|") -eq (($rows[2] | Select-Object -First $common) -join "|")) "the same states and animations on both copies ($common rows)"
}
Check ($ticks[1] -and $ticks[1] -eq $ticks[2]) "the goals on the same live ticks on both copies ($($ticks[1]) / $($ticks[2]))"
foreach ($l in Get-Content (Join-Path $match "summary.txt") -ErrorAction SilentlyContinue | Where-Object { $_ -match "^(PASS|FAIL|result)|digests" }) { Say "  otp_match: $l" }
$text = Get-Content (Join-Path $match "summary.txt") -Raw -ErrorAction SilentlyContinue
$digest = @(1, 2 | ForEach-Object { Get-ChildItem $match -Filter "p$($_)_probe_digest_*.csv" -ErrorAction SilentlyContinue | Select-Object -First 1 })
$compared = if ($digest.Count -eq 2) { py (Join-Path $repo "tools\analysis\digest_compare.py") $digest[0].FullName $digest[1].FullName } else { "no digests" }
$compared | Set-Content (Join-Path $Out "digest_p1_p2.txt")
$first = $compared | Select-String "common ticks:|differing ticks from kickoff: \d+|no digests"
Check ("$first" -match "differing ticks from kickoff: 0\b") "the copies' simulation digests: $first"
Check ($text -match "(?m)^PASS no copy out of step") "no copy out of step"
Say "result: $(if ($failed) { "FAIL ($failed)" } else { 'PASS' })"
if ($failed) { exit 1 }
