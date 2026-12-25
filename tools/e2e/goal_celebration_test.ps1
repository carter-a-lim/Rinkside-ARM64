# E2E: a player's own celebrations after a goal, under the goal camera (online/client/match/goal_camera.h). An offline Play Now
# match (bench_playnow.ps1 -Classic, the pad on the home team) with goals forced while the pad's own player has the puck, so he
# scores; after each goal the pad presses something else, and the window is captured through the goal camera's hold.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\goal_celebration_test.ps1 -GameRoot <game> [-Exe <build>] [-Out <dir>]
#   -Presses <list>  one a goal, "<button or axis command>@<seconds after the goal>" (dev_pad.cpp's commands; none: nothing), several joined by +
#
# Output: <Out>\summary.txt, goal<n>_<press>_<t>s.png, sheet.png (a row a goal), game.log.
# PASS: every goal his, the presses reached the game, and at least one celebration of his own came of them.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$Out = "out\e2e\goal-celebration",
    # Right stick up first: without it the automatic arms-up starts 0.67 s after the goal.
    [string[]]$Presses = @("LT 2500@0.02", "RY 32000 1500@0.02+LT 1200@1.6", "RY 32000 1500@0.02+X 1200@1.6", "RY 32000 1500@0.02+Y 1200@1.6", "RY 32000 1500@0.02+B 1200@1.6"),
    [string]$Hold = "",   # LT or RT, held from before the goal to 3.3 s after it
    [int]$Seconds = 600
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $repo $Out }
if (Get-Process nhllegacy -ErrorAction SilentlyContinue) { throw "a game is running: close it first" }
Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $Out | Out-Null
$summary = Join-Path $Out "summary.txt"; $failed = 0
function Say([string]$s) { $line = "[goal-celebration] $s"; Write-Host $line; Add-Content $summary $line }
function Check([bool]$ok, [string]$what) { if (-not $ok) { $script:failed++ }; Say "$(if ($ok) { 'PASS' } else { 'FAIL' }): $what" }
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class CeWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[CeWin]::SetProcessDPIAware() | Out-Null
$exePath = if ([IO.Path]::IsPathRooted($Exe)) { $Exe } else { Join-Path $repo $Exe }
function Game { Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exePath } }   # this test's copy only
function Shot([string]$path) {
    $p = Game | Select-Object -First 1
    $r = New-Object CeWin+RECT
    if (-not $p -or $p.MainWindowHandle -eq 0 -or -not [CeWin]::GetClientRect($p.MainWindowHandle, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [CeWin]::PrintWindow($p.MainWindowHandle, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save($path); $bmp.Dispose()
}
function Text([string]$log) {
    try { $fs = [IO.File]::Open($log, "Open", "Read", "ReadWrite, Delete"); try { (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() } } catch { "" }
}
$tag = "goal-celebration"; $run = Join-Path $repo "out\bench\$tag"
$log = Join-Path $run "bench.log"; $pad = Join-Path $run "pad.txt"
Remove-Item -Force $log -ErrorAction SilentlyContinue
$events = (0..($Presses.Count * 4) | ForEach-Object { "$(90 + 120 * $_):goal:user" }) -join ";"
$bench = Start-Process powershell -PassThru -WindowStyle Hidden -ArgumentList @(
    "-ExecutionPolicy", "Bypass", "-File", "`"$(Join-Path $PSScriptRoot 'bench_playnow.ps1')`"", "-GameRoot", "`"$GameRoot`"", "-Exe", "`"$Exe`"",
    "-Classic", "-PadOpen", "-Seconds", $Seconds, "-FpsCap", "60", "-Tag", $tag, "-PadSide", "Home",
    "-Env", "NHL_DET_CAMGATE=1,NHL_SCORER_BANNER_ANYMODE=1,NHL_GOAL_CAM_HOLD_ANYMODE=1,NHL_TEST_EVENTS=$events")
$times = 0.5, 1.0, 1.5, 2.0, 2.4, 2.8, 3.2
$seen = 0; $n = 0; $end = (Get-Date).AddSeconds($Seconds + 240); $skip = Get-Date
$carried = 0
$goalPattern = "(?m)^\[(\S+ [\d:.]+)\].*\[scorer-banner\] goal: (player \d+)"
while ($n -lt $Presses.Count -and (Get-Date) -lt $end -and -not $bench.HasExited) {
    Start-Sleep -Milliseconds 60
    $text = Text $log; $goals = [regex]::Matches($text, $goalPattern)
    # The pad's player has the puck: he shoots it, since the forced goal takes a loose puck.
    $has = [regex]::Matches($text, "has the puck: he scores").Count
    if ($has -gt $carried) { $carried = $has; Add-Content $pad (@("RY -32000 250", "RY 32000 150") + $(if ($Hold) { "$Hold on" })) }
    if ($goals.Count -le $seen) {
        # Past the replay and the faceoff's cut-scene.
        if ($seen -and (Get-Date) -gt $skip) { try { Add-Content $pad "A" } catch {}; $skip = (Get-Date).AddSeconds(3) }
        continue
    }
    $at = [datetime]::ParseExact($goals[$goals.Count - 1].Groups[1].Value.Substring(0, 23), "yyyy-MM-dd HH:mm:ss.fff", $null)
    $seen = $goals.Count; $press = $Presses[$n]; $name = $press -replace '[ @+]', '_'
    $who = [regex]::Matches((Text $log), "goal by (the CPU|a human)'s player")
    # Another player's goal is not this player's celebration: the same press again at the next one.
    if ($who.Count -and $who[$who.Count - 1].Groups[1].Value -eq "the CPU") {
        if ($Hold) { Add-Content $pad "$Hold off" }
        $skip = (Get-Date).AddSeconds(8); continue
    }
    $n++
    Say "goal $n by $($goals[$seen - 1].Groups[2].Value) ($(if ($who.Count) { $who[$who.Count - 1].Groups[1].Value })): $press"
    $steps = @($times | ForEach-Object { @{ at = $_; press = $null } })
    if ($press -ne "none") { foreach ($one in $press -split "\+") { $cmd, $when = $one -split "@"; $steps += @{ at = [double]$when; press = $cmd } } }
    foreach ($s in $steps | Sort-Object { $_.at }) {
        $wait = ($at.AddSeconds($s.at) - (Get-Date)).TotalMilliseconds; if ($wait -gt 0) { Start-Sleep -Milliseconds $wait }
        if ($s.press) { Add-Content $pad $s.press } else { Shot (Join-Path $Out ("goal{0}_{1}_{2}s.png" -f $n, $name, $s.at)) }
    }
    if ($Hold) { Add-Content $pad "$Hold off" }
    $skip = (Get-Date).AddSeconds(6)
}
Game | Stop-Process -Force
if (-not $bench.HasExited) { Stop-Process -Id $bench.Id -Force -ErrorAction SilentlyContinue }
if (Test-Path $log) { Copy-Item $log (Join-Path $Out "game.log") }
$text = Text $log
Check ($n -eq $Presses.Count) "$n of $($Presses.Count) goals by the pad's player ($seen in all)"; $seen = $n
# The game saw the pad: its controller record (buttons and first stick byte, then the triggers) changes after a goal with a press.
$pads = @([regex]::Matches($text, "goal \+\d+ ticks: controller \d+'s player \d+: state \d+ action \d+ anim \d+ pad ([0-9A-F ]{26})") | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
if (@($Presses | Where-Object { $_ -ne "none" }).Count) { Check ($pads.Count -ge 3) "the presses reached the game ($($pads.Count) different controller records)" }
$own = @([regex]::Matches($text, "goal \+(\d+) ticks: controller \d+'s player \d+: state \d+ action \d+ anim (5[4-9]) ") | ForEach-Object { "$($_.Groups[2].Value) at +$($_.Groups[1].Value)" })
Say "celebrations of the player's own (animation at ticks after the goal): $(if ($own.Count) { $own -join ", " } else { "none" })"
Check ($own.Count -gt 0) "celebrations of his own came of the presses"
$sheet = New-Object Drawing.Bitmap (320 * $times.Count), (180 * [math]::Max(1, $seen)); $g = [Drawing.Graphics]::FromImage($sheet)
for ($n = 1; $n -le $seen; $n++) {
    for ($i = 0; $i -lt $times.Count; $i++) {
        $f = Get-ChildItem $Out -Filter "goal${n}_*_$($times[$i])s.png" | Select-Object -First 1
        if ($f) { $m = [Drawing.Bitmap]::FromFile($f.FullName); $g.DrawImage($m, 320 * $i, 180 * ($n - 1), 320, 180); $m.Dispose() }
    }
    $g.DrawString("$n $($Presses[$n - 1])", (New-Object Drawing.Font "Arial", 12), [Drawing.Brushes]::Red, 4, 180 * ($n - 1) + 30)
}
$g.Dispose(); $sheet.Save((Join-Path $Out "sheet.png")); $sheet.Dispose()
Say "result: $(if ($failed) { "FAIL ($failed)" } else { 'PASS' })"
if ($failed) { exit 1 }
