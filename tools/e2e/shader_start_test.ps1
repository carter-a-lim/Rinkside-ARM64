# The new graphics engine (documentation/renderer-direct.md) makes its shaders ready when the game opens. Five starts to
# the menus without a window, four of them at the same time, under a minute.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\shader_start_test.ps1 -Build <folder with nhllegacy.exe, its DLLs
#     and shaderc_shared.dll> -GameRoot <game> -Out <new folder> [-Seconds 45]
#
# Ways it can fail, one start each: a first launch does not use the list; what was drawn with is not remembered, because
# closing the window ends the process at once; damaged files stop the game or are believed; launches that died while
# preparing are repeated for ever; preparing never comes back after that.
# <Out>\<start>\game.log is each start's log, <Out>\result.txt the verdicts.
param([Parameter(Mandatory = $true)][string]$Build, [Parameter(Mandatory = $true)][string]$GameRoot,
      [Parameter(Mandatory = $true)][string]$Out, [int]$Seconds = 45)
$ErrorActionPreference = "Stop"
if (Test-Path $Out) { throw "$Out exists already" }
$Out = (New-Item -ItemType Directory $Out).FullName
$results = @()
$env:NHL_HEADLESS = "1"; $env:NHL_MUTE = "1"; $env:NHL_VK_BACKEND = "1"
foreach ($v in "NHL_DIRECT_RENDERER", "NHL_DIRECT_SHADERS", "NHL_DIRECT_PREPARE") { Remove-Item "env:$v" -ErrorAction SilentlyContinue }
function Start-Game($name, $shaders, [scriptblock]$prepare) {
    $dir = Join-Path $Out $name
    New-Item -ItemType Directory (Join-Path $dir "user") | Out-Null
    Get-ChildItem $Build -File | Copy-Item -Destination $dir
    if ($shaders) { Copy-Item -Recurse $shaders "$dir\direct_shaders" }
    [IO.File]::WriteAllText("$dir\nhl_enhancements.ini", "direct_renderer=1`nfps_cap=60`n")
    & $prepare "$dir\direct_shaders"
    $p = Start-Process "$dir\nhllegacy.exe" -WorkingDirectory $dir -PassThru -WindowStyle Hidden -ArgumentList @(
        "--game_data_root=`"$GameRoot`"", "--user_data_root=`"$dir\user`"", "--cache_root=`"$dir\cache`"", "--log_file=`"$dir\game.log`"")
    [pscustomobject]@{ Dir = $dir; Process = $p; Until = (Get-Date).AddSeconds($Seconds) }
}
# `ready`: end it once the shaders are ready and saved; otherwise once it has drawn for ten seconds.
function Get-Outcome($start, $ready) {
    $dir = $start.Dir; $p = $start.Process
    do {
        Start-Sleep -Milliseconds 500
        $log = if (Test-Path "$dir\game.log") { [string](Get-Content "$dir\game.log" -Raw) } else { "" }
        $frames = @([regex]::Matches($log, '\[nhl-vk-fps\] fps=([\d.]+)') | Where-Object { [double]$_.Groups[1].Value -gt 0 }).Count
        $done = if ($ready) { $log -match 'pipelines ready' -and $frames -gt 2 -and (Test-Path "$dir\direct_shaders\known.bin") } else { $frames -ge 10 }
    } until ($done -or $p.HasExited -or (Get-Date) -gt $start.Until)
    if ($done) { Start-Sleep 3 }  # Saving comes a second later.
    $alive = -not $p.HasExited
    if ($alive) { $p.Kill(); $p.WaitForExit() }
    $counts = [regex]::Match($log, 'preparing (\d+) pipelines from earlier and (\d+) from the list')
    [pscustomobject]@{
        Alive = $alive; Draws = $frames -gt 2; New = $log -match 'direct renderer running'
        Own = $counts.Success -and [int]$counts.Groups[1].Value -gt 0; Listed = $counts.Success -and [int]$counts.Groups[2].Value -gt 0
        Ready = $log -match 'pipelines ready'; Marker = Test-Path "$dir\direct_shaders\preparing"; Text = $counts.Value
    }
}
function Check($name, $start, $want) {
    $got = Get-Outcome $start $want.Ready
    $want += @{ Alive = $true; Draws = $true; New = $true }
    $bad = @($want.Keys | Where-Object { $got.$_ -ne $want[$_] } | ForEach-Object { "$_ is $($got.$_)" })
    $line = if ($bad) { "FAIL $name : $($bad -join ', ') ($($got.Text))" } else { "PASS $name ($($got.Text))" }
    $script:results += $line; Write-Host $line
}
Check "first launch: from the list" (Start-Game "first" "" { }) @{ Own = $false; Listed = $true; Ready = $true; Marker = $false }
$saved = "$Out\first\direct_shaders"
$second = Start-Game "second" $saved { }
$damaged = Start-Game "damaged" $saved { param($d)
    $b = [IO.File]::ReadAllBytes("$d\known.bin"); foreach ($i in 1..20) { $b[[int]($b.Length * $i / 21)] = $b[[int]($b.Length * $i / 21)] -bxor 255 }; [IO.File]::WriteAllBytes("$d\known.bin", $b)
    $b = [IO.File]::ReadAllBytes("$d\pipelines.bin"); [IO.File]::WriteAllBytes("$d\pipelines.bin", $b[0..[int]($b.Length / 2)]) }
$unfinished = Start-Game "unfinished" $saved { param($d) Set-Content "$d\preparing" "3" }
$later = Start-Game "later" $saved { param($d) Set-Content "$d\preparing" "3"; (Get-Item "$d\preparing").LastWriteTime = (Get-Date).AddDays(-2) }
Check "second launch: remembered, though the first was ended at once" $second @{ Own = $true; Ready = $true; Marker = $false }
Check "damaged files: from the list instead" $damaged @{ Own = $false; Listed = $true; Ready = $true; Marker = $false }
Check "three unfinished launches: nothing prepared" $unfinished @{ Own = $false; Listed = $false; Ready = $false; Marker = $true }
Check "two days later: prepared again" $later @{ Own = $true; Ready = $true; Marker = $false }
$results | Set-Content -Encoding ascii "$Out\result.txt"
if ($results -match '^FAIL') { exit 1 }
