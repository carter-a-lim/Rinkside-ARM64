# The new graphics engine (documentation/renderer-direct.md) chosen in the settings: does the game start with it, and
# does it go back to the standard engine when the new one can't run? Four starts without a window, at the same time, about 20 s.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\engine_fallback_test.ps1 -Build <folder with nhllegacy.exe, its
#     DLLs and shaderc_shared.dll> -GameRoot <game> -Out <new folder> [-Seconds 20]
#
# Ways it can fail, one start each: the new engine is chosen but does not draw; the last launch died while it started and
# the game tries again for ever; the shader compiler is missing; the setting is off and it starts anyway.
# <Out>\<start>\game.log is each start's log, <Out>\result.txt the verdicts.
param([Parameter(Mandatory = $true)][string]$Build, [Parameter(Mandatory = $true)][string]$GameRoot,
      [Parameter(Mandatory = $true)][string]$Out, [int]$Seconds = 20)
$ErrorActionPreference = "Stop"
if (Test-Path $Out) { throw "$Out exists already" }
$Out = (New-Item -ItemType Directory $Out).FullName
$results = @()
$env:NHL_HEADLESS = "1"; $env:NHL_MUTE = "1"; $env:NHL_VK_BACKEND = "1"
foreach ($v in "NHL_DIRECT_RENDERER", "NHL_DIRECT_SHADERS") { Remove-Item "env:$v" -ErrorAction SilentlyContinue }
# A Vulkan SDK on this PC has the shader compiler too; players have none.
$env:PATH = ($env:PATH -split ';' | Where-Object { -not ($_ -and (Test-Path (Join-Path $_ "shaderc_shared.dll") -ErrorAction SilentlyContinue)) }) -join ';'
function Start-Game($name, $chosen, [scriptblock]$prepare) {
    $dir = Join-Path $Out $name
    New-Item -ItemType Directory (Join-Path $dir "user") | Out-Null
    Get-ChildItem $Build -File | Copy-Item -Destination $dir
    # Shaders already compiled are only saved time.
    if (Test-Path "$Build\direct_shaders") { Copy-Item -Recurse "$Build\direct_shaders" $dir }
    [IO.File]::WriteAllText("$dir\nhl_enhancements.ini", "direct_renderer=$chosen`nfps_cap=60`n")
    & $prepare $dir
    $p = Start-Process "$dir\nhllegacy.exe" -WorkingDirectory $dir -PassThru -WindowStyle Hidden -ArgumentList @(
        "--game_data_root=`"$GameRoot`"", "--user_data_root=`"$dir\user`"", "--cache_root=`"$dir\cache`"", "--log_file=`"$dir\game.log`"")
    [pscustomobject]@{ Dir = $dir; Process = $p; Until = (Get-Date).AddSeconds($Seconds) }
}
function Get-Outcome($start) {
    $dir = $start.Dir; $p = $start.Process
    $ended = $p.WaitForExit([Math]::Max(1, ($start.Until - (Get-Date)).TotalMilliseconds))
    if (-not $ended) { $p.Kill(); $p.WaitForExit() }
    $log = Get-Content "$dir\game.log" -Raw
    $frames = [regex]::Matches($log, '\[nhl-vk-fps\] fps=([\d.]+)') | ForEach-Object { [double]$_.Groups[1].Value } | Where-Object { $_ -gt 0 }
    $ini = Get-Content "$dir\nhl_enhancements.ini" -Raw
    [pscustomobject]@{
        Alive = -not $ended; Draws = @($frames).Count -gt 2; New = $log -match 'direct renderer running'
        Chosen = $ini -match '(?m)^direct_renderer=1'; Told = $ini -match '(?m)^direct_renderer_failed=1'
        Kept = $ini -match '(?m)^fps_cap=60'; Marker = Test-Path "$dir\direct_shaders\starting"
    }
}
function Check($name, $start, $want) {
    $got = Get-Outcome $start
    $bad = @($want.Keys | Where-Object { $got.$_ -ne $want[$_] } | ForEach-Object { "$_ is $($got.$_)" })
    $line = if ($bad) { "FAIL $name : $($bad -join ', ')" } else { "PASS $name" }
    $script:results += $line; Write-Host $line
}
$chosen = Start-Game "chosen" 1 { }
$died = Start-Game "died" 1 { param($d) New-Item -ItemType Directory -Force "$d\direct_shaders" | Out-Null; Set-Content "$d\direct_shaders\starting" "1" }
$noCompiler = Start-Game "no-compiler" 1 { param($d) Remove-Item "$d\shaderc_shared.dll" }
$notChosen = Start-Game "not-chosen" 0 { }
$back = @{ Alive = $true; Draws = $true; New = $false; Chosen = $false; Told = $true; Kept = $true; Marker = $false }
Check "chosen: the new engine draws" $chosen @{ Alive = $true; Draws = $true; New = $true; Chosen = $true; Told = $false; Kept = $true; Marker = $false }
Check "died last time: back to the standard engine" $died $back
Check "no shader compiler: back to the standard engine" $noCompiler $back
Check "not chosen: the standard engine" $notChosen @{ Alive = $true; Draws = $true; New = $false; Chosen = $false; Told = $false; Kept = $true; Marker = $false }
$results | Set-Content -Encoding ascii "$Out\result.txt"
if ($results -match '^FAIL') { exit 1 }
