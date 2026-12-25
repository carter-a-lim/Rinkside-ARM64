# Unattended gameplay benchmark: boots a build with a fresh profile, drives the
# menus into a CPU-vs-CPU Play Now game with the scripted pad (NHL_DEV_PAD,
# shared/diagnostics/dev_pad.cpp), lets it play, then prints the frame-rate summary from
# tools/analysis/bench_fps.py and the sim CPU per live-play tick (tools/analysis/bench_pair.py).
#
# By default (documentation/workflows/test-speed-bench.md) every step waits on the game's state
# instead of a fixed sleep, the pipeline cache is a warm one kept across runs,
# measuring starts at the first live-play tick after the opening faceoff, and
# every run plays the same match (NHL_DET_RNGSEED, NHL_DET_TICKCLOCK,
# NHL_DET_CAMGATE, NHL_DEV_BENCHSEED, probe on). -Classic runs the old fixed-wait script with a
# fresh cache, as before.
#
# Usage (from the repo root):
#   powershell -ExecutionPolicy Bypass -File tools\e2e\bench_playnow.ps1 -GameRoot "C:\Games\NHL Legacy\game"
#   -Exe <path>       build to measure (default: the optimized build)
#   -Seconds <n>      seconds of on-ice play to measure (default 20, all the live play before
#                     seed 1's first long stoppage; -Classic 180)
#   -FpsCap <n|-1>    NHL_FPS_CAP for the run (default -1 = uncapped)
#   -Tag <name>       run folder name under out\bench (default: timestamp)
#   -Env <k=v,...>    extra environment variables for A/B runs
#   -Cache <dir>      shader/pipeline cache dir to reuse across runs (default:
#                     out\bench\cache-warm; -Classic or -FreshCache: a fresh one
#                     per run, so every pipeline compiles in play, for stutter tests)
#   -FreshCache       a fresh pipeline cache on the fast path
#   -Seed <n>         the match's seed on the fast path (default 1)
#   -Classic          the old script: fixed waits, fresh cache, 15 s settle
#   -PadSide Away|Home  (-Classic) the scripted pad controls a player on that team (it stays idle)
#   -CpuVsCpu         explicitly centre the controller on the fast menu path and capture confirmation
#   -LeaveRunning     return control and keep the match open after measurements
#   -Affinity <hex>   logical processors the game may use while measured, a stand-in for a smaller
#                     CPU (F = the first four). Set once in play: the SDK resets it at boot
#   -Shots <n>        n extra screenshots spread over the measured play
#                     (play_01.png ...), for checking rendering changes
#   -PadOpen         no wait on the pad during the play: the caller appends its own commands to pad.txt meanwhile
#                    (after a "wait" they would only run once it is over)
#   -PadMoves <file>  dev pad commands played over the measured play in place of its wait (the run still
#                     stops at -Seconds + 60 s; tools/e2e/goalie_interference_test.ps1)
#   -PauseMenu        after measuring, open the pause menu and shoot it (06_pause.png) and the
#                     next item (07_pause_down.png): its stock items (Exit) must still show
#   -ExtraArgs <s>    extra game command-line flags, e.g. SDK cvars
#                     ("--vulkan_allow_present_mode_immediate=false")
#   -UserFiles <dir>  files copied into the fresh user-data dir (old saves for a test), the
#                     first-run menus still walked (tools/e2e/pwhl_check.ps1)
#   -Profile <dir>    user-data dir to copy in as the profile (default:
#                     out\bench\profile-template if present). A profile that has
#                     played Play Now once boots straight into that matchup on
#                     START, skipping every menu. Without one the script walks
#                     the first-run menus, which occasionally drop a press.
#
# Every run starts from a copy of the profile (or a new, empty user-data dir),
# so the menu path is the same each time. Shots of the key screens land in the
# run folder for checking that the script really reached gameplay.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [int]$Seconds = 0,
    [int]$FpsCap = -1,
    [string]$Tag = "",
    [string]$Env = "",
    [string]$Cache = "",
    [string]$Profile = "",
    [string]$UserFiles = "",
    [string]$ExtraArgs = "",
    [string]$Affinity = "",
    [int]$Shots = 0,
    [string]$PadMoves = "",
    [switch]$PadOpen,
    [switch]$Classic,
    [ValidateSet("", "Away", "Home")][string]$PadSide = "",   # -Classic: the pad plays for that team instead of neither
    [switch]$FreshCache,
    [switch]$PauseMenu,
    [switch]$CpuVsCpu,
    [switch]$LeaveRunning,
    [uint32]$Seed = 1
)
if (-not $env:NHL_MUTE) { $env:NHL_MUTE = "1" }   # test copies stay silent (NHL_MUTE=0 to hear them)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$exePath = if ([IO.Path]::IsPathRooted($Exe)) { $Exe } else { Join-Path $repo $Exe }
if (-not (Test-Path $exePath)) { throw "build not found: $exePath" }
if (-not $Seconds) { $Seconds = if ($Classic) { 180 } else { 20 } }
if (-not $Tag) { $Tag = Get-Date -Format "yyyyMMdd-HHmmss" }
$run = Join-Path $repo "out\bench\$Tag"
if (Test-Path $run) { Remove-Item -Recurse -Force $run }
$cacheDir = if ($Cache) { [IO.Path]::GetFullPath($Cache) }
            elseif ($Classic -or $FreshCache) { Join-Path $run "cache" }
            else { Join-Path $repo "out\bench\cache-warm" }
New-Item -ItemType Directory -Force (Join-Path $run "user"), $cacheDir | Out-Null
if (-not $Profile -and -not $UserFiles) {
    $tpl = Join-Path $repo "out\bench\profile-template"
    if (Test-Path $tpl) { $Profile = $tpl }
}
if (-not $Classic -and -not $Profile) { throw "the fast path needs a profile (out\bench\profile-template, documentation/workflows/test-speed-bench.md)" }
if ($UserFiles) { Copy-Item -Recurse (Join-Path $UserFiles "*") (Join-Path $run "user") -Force }
if ($Profile) {
    Remove-Item -Recurse -Force (Join-Path $run "user")
    Copy-Item -Recurse $Profile (Join-Path $run "user")
    # English remembered (shared/app/language.cpp): no language picker, which waits ~30 s for a press.
    $lang = Join-Path $run "user\language.txt"
    if (-not (Test-Path $lang)) { Set-Content -Path $lang -Value "0" -Encoding ascii }
}
$pad = Join-Path $run "pad.txt"
$log = Join-Path $run "bench.log"
. (Join-Path $PSScriptRoot "logscan.ps1")

# The scripted pad (shared/diagnostics/dev_pad.cpp) runs the command file in order, so this
# script feeds it a step at a time and checks the game's state between steps:
# [nhl-vk-fps] reports draws/frame, ~60-100 in menus and 1000+ on the ice.
Set-Content -Path $pad -Value ""
# The game reads the file while it runs, so a write can briefly find it locked.
function Send([string[]]$lines) {
    for ($try = 1; ; $try++) {
        try { Add-Content -Path $pad -Value ($lines -join "`r`n"); return }
        catch [System.IO.IOException] { if ($try -ge 20) { throw } ; Start-Sleep -Milliseconds 100 }
    }
}
function LastDraws {
    $m = LogMatch $log "draws/frame=(\d+)" -Last
    if ($m) { return [int]$m.Groups[1].Value } else { return 0 }
}
# True once three consecutive samples (~6 s) show on-ice draw counts.
function WaitGameplay([int]$timeoutSec) {
    $end = (Get-Date).AddSeconds($timeoutSec)
    $streak = 0
    while ((Get-Date) -lt $end -and -not $p.HasExited) {
        Start-Sleep -Seconds 2
        if ((LastDraws) -ge 1000) { if (++$streak -ge 3) { return $true } } else { $streak = 0 }
    }
    return $false
}
# From the main menu into a CPU-vs-CPU Play Now game (pad left in the middle).
$fromMainMenu = @(
    "shot 02_main_menu", "A",   # Play
    "wait 5000", "A",           # Play Now
    # The pad in the middle (LEFT twice ends on Away from any side, RIGHT back to the middle):
    # on a team, an idle pad's side was never scored on and CPU-vs-CPU runs went goalless.
    # -PadSide: LEFT twice for Away, or on to Home (RIGHT from the middle); no side prompt then.
    "wait 8000", "LEFT", "wait 600", "LEFT", "wait 600"
) + $(switch ($PadSide) {
    "Away" { @("wait 1000") }
    "Home" { @("RIGHT", "wait 600", "RIGHT", "wait 1000") }
    default { @("RIGHT", "wait 1000") }
}) + @(
    "shot 03_teams", "A"        # teams
) + $(if ($PadSide) { @("wait 2500") } else {
    @("wait 2000", "UP", "wait 500", "A")   # "You have not chosen a side. ... continue?" (default No): Yes
}) + @(
    "wait 10000", "A",          # jerseys
    "wait 20000", "A",          # Advance to Gameplay
    "wait 30000", "START",      # starting lineups
    "wait 15000", "A", "wait 2000", "A"      # skip the intro
)
# First-run prompts of a brand-new profile, ending on the main menu.
$firstRun = @(
    "wait 8000", "A",           # gamer type
    "wait 8000", "A",           # gameplay style
    "wait 8000", "A",           # controller settings
    "wait 8000", "A",           # favorite team
    "wait 10000", "A",          # tutorial: No
    "wait 8000"
)

# Only this build's copies: other test copies may be running from other builds.
Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exePath } | Stop-Process -Force
$env:NHL_VK_BACKEND = "1"
$env:NHL_FPS_CAP = "$FpsCap"
$env:NHL_DEV_PAD = $pad
if (-not $Classic) {
    $env:NHL_PROBE = "1"           # per-tick A time and live flag (probe_digest_<pid>.csv)
    $env:NHL_DET_TICKCLOCK = "1"   # also logs the match load and the first A tick
    $env:NHL_DET_RNGSEED = "$Seed"
    $env:NHL_DEV_BENCHSEED = "$Seed"
    $env:NHL_DET_CAMGATE = "1"     # stoppages end on sim time, not on the render thread's
}
foreach ($kv in ($Env -split "," | Where-Object { $_ })) {
    $k, $v = $kv -split "=", 2
    Set-Item -Path "Env:$k" -Value $v
}
$gameArgs = @(
    "--game_data_root", "`"$GameRoot`"",
    "--user_data_root", "`"$(Join-Path $run 'user')`"",
    "--cache_root", "`"$cacheDir`"",
    "--log_file", "`"$log`""
)
$gameArgs += @($ExtraArgs -split " " | Where-Object { $_ })
$p = Start-Process -FilePath $exePath -WorkingDirectory $run -PassThru -ArgumentList $gameArgs
Write-Host "[bench] running $Tag (pid $($p.Id))"
$clock = [Diagnostics.Stopwatch]::StartNew()
function Seen([string]$text) { [bool](LogMatch $log ([regex]::Escape($text))) }
# The probe's digest row of an A tick ends in ",<live>". The last line can be half written,
# so read the one before it.
function Live {
    $f = Get-ChildItem $run -Filter "probe_digest_*.csv" -ErrorAction SilentlyContinue | Select-Object -First 1
    $f -and (@(Get-Content $f.FullName -Tail 2)[0] -match ",1$")
}
# Presses $button every $every s until $done is true, checking every 0.5 s.
function PressUntil([string]$button, [double]$every, [int]$timeoutSec, [scriptblock]$done, [string]$what) {
    $end = $clock.Elapsed.TotalSeconds + $timeoutSec
    $next = 0
    while (-not (& $done)) {
        if ($p.HasExited -or $clock.Elapsed.TotalSeconds -gt $end) {
            Send @("shot 99_stuck"); Start-Sleep -Seconds 2
            if (-not $p.HasExited) { $p.Kill() }
            Write-Host "[bench] FAILED: no $what after $timeoutSec s (see 99_stuck.png in $run)"
            exit 1
        }
        if ($button -and $clock.Elapsed.TotalSeconds -ge $next) { Send @($button); $next = $clock.Elapsed.TotalSeconds + $every }
        Start-Sleep -Milliseconds 500
    }
    Write-Host ("[bench] {0,5:N1} s  {1}" -f $clock.Elapsed.TotalSeconds, $what)
}
if (-not $Classic) {
    # The title shows ~10 s in but takes START only once boot loading ends (~45 s).
    PressUntil "" 0 120 { (LastDraws) -ge 55 } "title"
    PressUntil "START" 3 120 { (LastDraws) -ge 85 } "main menu"
    # Play, Play Now, teams, jerseys, Advance to Gameplay: each takes A when ready.
    if ($CpuVsCpu) {
        PressUntil "A" 1.5 80 { Seen "team-for-side native first called" } "team selection"
        # The teams appear before their assets finish loading. Like the classic
        # route, let that load finish so the game sees the final RIGHT press.
        Send @("wait 8000", "LEFT", "wait 900", "LEFT", "wait 900", "RIGHT", "wait 1200",
               "shot teams", "A", "wait 1800", "shot confirm", "mark check-sides")
        PressUntil "" 0 30 { Seen "mark check-sides" } "side selection"
        # Advancing directly to jerseys commits the teams immediately. With
        # no side selected, the setter only runs after accepting the prompt.
        if (Seen "team-for-side setter first called") {
            if (-not $p.HasExited) { $p.Kill() }
            throw "CPU vs CPU skipped the no-side prompt. Check teams.png and confirm.png in $run."
        }
        Send @("UP", "wait 500", "A")
        PressUntil "" 0 15 { Seen "team-for-side setter first called" } "neutral controller"
    }
    PressUntil "A" 1.5 120 { Seen "tick clock re-based" } "match loading"
    PressUntil "START" 1.5 120 { Seen "runs from the first A tick" } "past the lineups"
    # Skip the intro with A on fixed A ticks (dev_pad "tick"), so the game sees each press on
    # the same game state in every run; seed 1's opening faceoff comes at tick 332. A press
    # in live play would change the match, so none comes later.
    Send @("tick 90 A", "tick 135 A", "tick 180 A")
    PressUntil "" 0 150 { Live } "live play (intro skipped)"
} else {
# Boot time varies and the title ignores START until it is ready, so press it
# every 6 s until the game is past the title: the title draws ~60 per frame,
# the main menu ~90+ and gameplay 1000+.
Start-Sleep -Seconds 40
Send @("shot 01_title")
for ($i = 0; $i -lt 25 -and -not $p.HasExited; $i++) {
    Send @("START")
    Start-Sleep -Seconds 6
    if ((LastDraws) -ge 85) { break }
}
if ($Profile) {
    # A saved profile sometimes resumes its last matchup straight from the
    # title screen; otherwise START lands on the main menu.
    if (-not (WaitGameplay 6)) {
        Write-Host "[bench] main menu: walking Play > Play Now"
        Send $fromMainMenu
    }
} else {
    Send ($firstRun + $fromMainMenu)
}
if (-not (WaitGameplay 240)) {
    Send @("shot 99_stuck")
    Start-Sleep -Seconds 2
    if (-not $p.HasExited) { $p.Kill() }
    Write-Host "[bench] FAILED: never reached gameplay (see 99_stuck.png in $run)"
    exit 1
}
Start-Sleep -Seconds 15   # past the opening faceoff animation
}
# Unfocused windows get throttled presents (and uneven frames), so put the game
# in front before measuring. Windows only lets a background process take the
# foreground right after a key event, hence the Alt tap.
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class BenchFg {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, IntPtr pid);
  [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool on);
  [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
  // A dialog that holds the foreground can refuse the plain call: share its input queue for it.
  public static bool Take(IntPtr h) {
    uint me = GetCurrentThreadId(), other = GetWindowThreadProcessId(GetForegroundWindow(), IntPtr.Zero);
    bool on = other != 0 && other != me && AttachThreadInput(me, other, true);
    BringWindowToTop(h); SetForegroundWindow(h);
    if (on) AttachThreadInput(me, other, false);
    return GetForegroundWindow() == h;
  }
}
'@
$p.Refresh()
if ($p.MainWindowHandle -ne [IntPtr]::Zero) {
    [BenchFg]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero)   # Alt down
    [BenchFg]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)   # Alt up
    [BenchFg]::ShowWindow($p.MainWindowHandle, 9) | Out-Null   # SW_RESTORE
    [BenchFg]::SetForegroundWindow($p.MainWindowHandle) | Out-Null
    for ($i = 0; $i -lt 5 -and [BenchFg]::GetForegroundWindow() -ne $p.MainWindowHandle; $i++) {
        Start-Sleep -Milliseconds 200
        [BenchFg]::Take($p.MainWindowHandle) | Out-Null
    }
}
if ($Affinity) {
    $p.ProcessorAffinity = [IntPtr][Convert]::ToInt64($Affinity, 16)
    $p.Refresh(); Write-Host ("game limited to logical processors 0x{0:X}" -f [int64]$p.ProcessorAffinity)
}
if ($Classic) { Start-Sleep -Seconds 1 }
$measure = @("shot 04_gameplay", "mark ingame")
if ($PadOpen) {
} elseif ($PadMoves) {
    $measure += @(Get-Content $PadMoves | Where-Object { $_.Trim() })
} elseif ($Shots -gt 0) {
    $step = [int]($Seconds * 1000 / ($Shots + 1))
    for ($s = 1; $s -le $Shots; $s++) { $measure += @("wait $step", ("shot play_{0:D2}" -f $s)) }
    $measure += "wait $($Seconds * 1000 - $step * $Shots)"
} else {
    $measure += "wait $($Seconds * 1000)"
}
$pauseSteps = if ($PauseMenu) { @("START", "wait 2500", "shot 06_pause", "DOWN", "wait 800", "shot 07_pause_down") } else { @() }
Send $(if ($PadOpen) { $measure } else { $measure + @("shot 05_end") + $pauseSteps + @("mark done") })
Write-Host "[bench] in gameplay; measuring $Seconds s"
# Game CPU over the measured play: what one server copy of a match would cost.
$p.Refresh(); $cpu0 = $p.TotalProcessorTime; $wall = [Diagnostics.Stopwatch]::StartNew()
# Other processes' CPU over the same time: a busy PC is the main source of run-to-run noise.
$others0 = @{}; Get-Process | Where-Object { $_.Id -ne $p.Id } | ForEach-Object { $others0[$_.Id] = $_.CPU }
$deadline = (Get-Date).AddSeconds($Seconds + $(if ($PadOpen) { 0 } else { 60 }))
while (-not $p.HasExited -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 500
    if (LogMatch $log "\[dev-pad\] mark done") { break }
}
if (-not $p.HasExited) {
    $p.Refresh(); $cpuS = ($p.TotalProcessorTime - $cpu0).TotalSeconds; $wallS = $wall.Elapsed.TotalSeconds
    Write-Host ("game CPU: {0:N1} s over {1:N1} s wall = {2:N2} cores" -f $cpuS, $wallS, ($cpuS / $wallS))
    $others = Get-Process | Where-Object { $others0.ContainsKey($_.Id) -and $_.Name -ne "Idle" -and $_.CPU } |
        ForEach-Object { [pscustomobject]@{ Name = $_.Name; Sec = $_.CPU - [double]$others0[$_.Id] } } | Sort-Object Sec -Descending
    Write-Host ("other processes' CPU: {0:N1} s (most: {1} {2:N1} s)" -f ($others | Measure-Object Sec -Sum).Sum, $others[0].Name, $others[0].Sec)
    if ($LeaveRunning) { Send @("real on") } else { $p.Kill() }
}
Start-Sleep -Milliseconds 500
Write-Host "[bench] log: $log"
python (Join-Path $repo "tools\analysis\bench_fps.py") $log --after-mark ingame
if ($env:NHL_PROBE -eq "1") {
    python (Join-Path $repo "tools\analysis\probe_ticks.py") $log
    $digest = Get-ChildItem $run -Filter "probe_digest_*.csv" | Select-Object -First 1
    if ($digest) { python (Join-Path $repo "tools\analysis\bench_pair.py") $digest.FullName --ticks ($Seconds * 30) }
}
Write-Host ("[bench] whole run {0:N0} s" -f $clock.Elapsed.TotalSeconds)
# Seconds in the measured window when the game window was in the background.
# The fps above counts frames the game rendered; this is what reached the
# screen (the in-game counter), which is lower when frames are dropped.
$afterMark = $false; $bg = 0; $fg = 0; $shown = @()
foreach ($line in Get-Content $log) {
    if ($line -match "\[dev-pad\] mark ingame") { $afterMark = $true }
    if ($afterMark -and $line -match "\[nhl-present\] fps=([\d.]+).* focus=(\d)") {
        if ($Matches[2] -eq "1") { $fg++; $shown += [double]$Matches[1] } else { $bg++ }
    }
}
if ($shown.Count) {
    $sorted = $shown | Sort-Object
    $avg = ($shown | Measure-Object -Average).Average
    Write-Host ("shown on screen: fps avg {0:N1}  median {1:N1}  5% low {2:N1}" -f $avg,
        $sorted[[int]($sorted.Count / 2)], $sorted[[int]($sorted.Count * 0.05)])
}
Write-Host "window focused: $fg s, in background: $bg s$(if ($bg -gt 0) { '  (WARNING: background seconds are throttled)' })"
