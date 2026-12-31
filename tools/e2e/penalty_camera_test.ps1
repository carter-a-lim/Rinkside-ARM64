# E2E: the penalty shot camera follows the shooter the same way at every frame rate (shared/gameplay/camera_spring.cpp).
#
# Plays CPU against CPU once per frame rate, side by side, with a penalty shot early on (NHL_TEST_EVENTS), hidden and
# muted, and compares where the camera stands for the same places of the shooter with the 60 fps run.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\penalty_camera_test.ps1 -GameRoot <game> -Exe <build>\nhllegacy.exe [-Fps 60,240,-1]
#   -Fps <list>   frame rates, 60 first (-1: no limit). Three at a time run side by side.
#   -Profile <d>  a saved profile (bench_playnow.ps1 -Profile)
#   -Off          NHL_CAM_SPRING=0: how it was (240 stands still, more runs away); the test then FAILs
#   -Standard     the Standard engine; three copies at a time may not reach 240 fps with it
#
# A run that did not reach its frame rate proves nothing and FAILs (no limit: at least 180, where the bug shows).
#
# Output: <Out>\summary.txt, the camera for each place of the shooter, PASS/FAIL per frame rate. Exit code 0: all passed.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [int[]]$Fps = @(60, 240, -1),
    [string]$Profile = "",
    [string]$Out = "out\e2e\penalty-camera",
    [double]$Tolerance = 0.6,
    [switch]$Off,
    [switch]$Standard
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $repo $Out }
New-Item -ItemType Directory -Force $Out | Out-Null
$summary = Join-Path $Out "summary.txt"; Set-Content $summary ""
function Say([string]$s) { Write-Host $s; Add-Content $summary $s }

if (-not [IO.Path]::IsPathRooted($Exe)) { $Exe = Join-Path $repo $Exe }
$exeDir = Split-Path $Exe
$vars = "NHL_MUTE=1,NHL_HEADLESS=1,NHL_CAM_PROBE=1,NHL_TEST_EVENTS=60:penalty-shot:home"
if ($Off) { $vars += ",NHL_CAM_SPRING=0" }
$vars += ",NHL_DIRECT_RENDERER=$(if ($Standard) { 0 } else { 1 })"
for ($i = 0; $i -lt $Fps.Count; $i += 3) {
    $runs = foreach ($f in $Fps[$i..([Math]::Min($i + 2, $Fps.Count - 1))]) {
        # A folder each: bench_playnow.ps1 closes other copies of its own exe.
        $dir = "$Out\game$f"; New-Item -ItemType Directory -Force $dir | Out-Null
        Get-ChildItem $exeDir -File | Where-Object { $_.Extension -in ".exe", ".dll", ".ini", ".tsv" } | Copy-Item -Destination $dir
        $a = @("-ExecutionPolicy", "Bypass", "-File", "`"$PSScriptRoot\bench_playnow.ps1`"", "-GameRoot", "`"$GameRoot`"", "-Exe", "`"$dir\nhllegacy.exe`"", "-Tag", "penalty-camera$f",
               "-CpuVsCpu", "-Seconds", 24, "-FpsCap", $f, "-Cache", "`"$Out\cache$f`"", "-Env", "`"$vars`"")
        if ($Profile) { $a += "-Profile", "`"$Profile`"" }
        $p = Start-Process powershell -PassThru -WindowStyle Hidden -WorkingDirectory $repo -RedirectStandardOutput "$Out\run$f.txt" -ArgumentList $a
        $null = $p.Handle; $p
        Start-Sleep -Seconds 1
    }
    $runs | Wait-Process
}

$places = 4, 6, 8, 10, 12, 14, 16, 18, 20, 22
$track = @{}
foreach ($f in $Fps) {
    $rows = foreach ($m in Select-String -Path (Join-Path $repo "out\bench\penalty-camera$f\bench.log") -Pattern '^\[\S+ ([\d:.]+)\].*shootout-camera\] SO\d.* followed (-?\d+) \(z (\S+)\).*camera at \(\S+?,\S+?,(\S+?)\)' -ErrorAction SilentlyContinue) {
        $g = $m.Matches[0].Groups
        [pscustomobject]@{ T = [timespan]::Parse($g[1].Value).TotalSeconds; Who = [int]$g[2].Value; Shooter = [double]$g[3].Value; Camera = [double]$g[4].Value }
    }
    # The camera where the shooter is at each of these places, between the two log lines around it: lines come at
    # different moments in each run. The first is past the cut to this camera.
    $rows = @($rows | Where-Object { $_.Who -ge 0 -and $_.Shooter -ne 0 })
    $track[$f] = @(foreach ($z in $places) {
        for ($k = 1; $k -lt $rows.Count; $k++) {
            $a = $rows[$k - 1]; $b = $rows[$k]
            if ([Math]::Abs($a.Shooter) -lt $z -and [Math]::Abs($b.Shooter) -ge $z) {
                $a.Camera + ($b.Camera - $a.Camera) * ($z - [Math]::Abs($a.Shooter)) / ([Math]::Abs($b.Shooter) - [Math]::Abs($a.Shooter)); break
            }
        }
    })
}
Say ("shooter  " + (($Fps | ForEach-Object { "{0,6} fps: camera" -f $_ }) -join "  "))
for ($k = 0; $k -lt $places.Count; $k++) { Say (("{0,7:N1}  " -f $places[$k]) + (($Fps | ForEach-Object { if ($k -lt $track[$_].Count) { "{0,18:N1}" -f $track[$_][$k] } else { " " * 18 } }) -join "  ")) }
$failed = 0
$reached = @{}
foreach ($f in $Fps) {
    $log = Join-Path $repo "out\bench\penalty-camera$f\bench.log"
    $seen = @(Select-String -Path $log -Pattern 'nhl-vk-fps\] fps=([\d.]+)' -ErrorAction SilentlyContinue | Select-Object -Last 14 | ForEach-Object { [double]$_.Matches[0].Groups[1].Value } | Sort-Object)
    $reached[$f] = if ($seen) { $seen[[int][Math]::Floor($seen.Count / 2)] } else { 0 }
}
foreach ($f in $Fps) {
    if ($track[$f].Count -ne $places.Count -or $track[$Fps[0]].Count -ne $places.Count) { Say "FAIL: $f fps: no whole penalty shot (see $Out\run$f.txt)"; $failed++; continue }
    $last = $places.Count - 1
    $worst = (0..$last | ForEach-Object { [Math]::Abs($track[$f][$_] - $track[$Fps[0]][$_]) } | Measure-Object -Maximum).Maximum
    $moved = [Math]::Abs($track[$f][$last] - $track[$f][0])
    $fast = $reached[$f] -ge $(if ($f -gt 0) { 0.85 * $f } else { 180 })
    $ok = $worst -le $Tolerance -and $moved -gt 8 -and $fast
    if (-not $ok) { $failed++ }
    Say ("{0}: {1} fps: the camera moved {2:N1} m, at most {3:N1} m from the {4} fps run; it ran at {5:N0} fps" -f $(if ($ok) { "PASS" } else { "FAIL" }), $f, $moved, $worst, $Fps[0], $reached[$f])
}
exit [int]($failed -gt 0)
