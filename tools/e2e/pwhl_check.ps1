# PWHL expansion E2E (documentation/game/pwhl.md): one offline Play Now match on a game root with the merged roster,
# old saves in the profile, the three rules forced on, and a called minor followed by a shorthanded goal.
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\pwhl_check.ps1 -Exe <nhllegacy.exe> -GameRoot <game> `
#       -Saves <folder of old save files> [-Seconds 240] [-Rules 7]
#
# -Saves: files named ROSTER*/SEASON*/DYNASTY*/BEAPRO* (any name: each goes in its own save folder of the test profile
# by its header). The run (bench_playnow.ps1 -Classic, light settings) then checks the game log for:
#   - each Season / Be a GM / Be a Pro save "converted to the PWHL layout", and every save at its new size after boot
#     (roster 2,697,804; Season 4,119,030; Be a GM 4,624,100; Be a Pro 5,581,772), the originals in save-backups;
#   - the rules acting (-Rules other than 0): "No Escape: penalized" and "lineup locked", "Jailbreak";
#   - with -Rules 0: no rule line at all (the control).
# Artifacts: out\pwhl\<tag>\ (report.txt, the game log, the bench shots, the converted saves' sizes).
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [Parameter(Mandatory = $true)][string]$Saves,
    [int]$Seconds = 240,
    [int]$Rules = 7,
    [string]$Tag = ""
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not $Tag) { $Tag = "rules$Rules-" + (Get-Date -Format "yyyyMMdd-HHmmss") }
$out = Join-Path $repo "out\pwhl\$Tag"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force $out | Out-Null
$report = Join-Path $out "report.txt"
function Say([string]$s) { Write-Host "[pwhl] $s"; Add-Content -Path $report -Value $s }

# The test profile: the old saves in a profile folder (B13E... as the rigs' profiles), one save folder each.
$profileDir = Join-Path $out "profile"
$saveRoot = Join-Path $profileDir "B13EBABEBABEBABE\454109EC\00000001"
New-Item -ItemType Directory -Force $saveRoot | Out-Null
Set-Content -Path (Join-Path $profileDir "language.txt") -Value "0" -Encoding ascii
$kinds = @{ "RosterFile" = "ROSTER"; "SeasonFile" = "SEASON"; "Dynasty" = "DYNASTY"; "BeAPros" = "BEAPRO" }
$targets = @{ "ROSTER" = 2697804; "SEASON" = 4119030; "DYNASTY" = 4624100; "BEAPRO" = 5581772 }
$seeded = @()
$n = 0
foreach ($f in Get-ChildItem -File $Saves) {
    $head = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($f.FullName), 0, 12).Split([char]0)[0]
    if (-not $kinds.ContainsKey($head)) { continue }
    $n++
    $name = "{0} 2026121700{1:D4}" -f $kinds[$head], $n
    New-Item -ItemType Directory -Force (Join-Path $saveRoot $name) | Out-Null
    Copy-Item $f.FullName (Join-Path $saveRoot "$name\$name")
    $seeded += [pscustomobject]@{ Name = $name; Kind = $kinds[$head]; Before = $f.Length; Source = $f.Name }
    Say ("seeded {0} ({1}, {2:N0} bytes)" -f $name, $f.Name, $f.Length)
}
if (-not $seeded) { throw "no old saves in $Saves" }

$env:NHL_MUTE = "1"
$envs = "NHL_PWHL_RULES=$Rules,NHL_3V3_TEST_PENALTIES=1,NHL_3V3_TEST_GAP=0,NHL_3V3_TEST_LIVE=1,NHL_3V3_TEST_DELAYED=1,NHL_TEST_EVENTS=24:penalty-whistle;95:goal:away;310:goal:away;535:goal:away"
$benchTag = "pwhl-$Tag"
Say "bench: $Seconds s of play, env $envs"
& powershell -ExecutionPolicy Bypass -File (Join-Path $repo "tools\e2e\bench_playnow.ps1") -GameRoot $GameRoot `
    -Exe $Exe -Classic -Seconds $Seconds -FpsCap 60 -Tag $benchTag -UserFiles $profileDir -Env $envs -Shots 4
$benchExit = $LASTEXITCODE
$bench = Join-Path $repo "out\bench\$benchTag"
Copy-Item -Recurse (Join-Path $bench "*") $out -ErrorAction SilentlyContinue
$log = Join-Path $bench "bench.log"
if (-not (Test-Path $log)) { Say "FAIL: no game log"; exit 1 }
$fail = @()
if ($benchExit -ne 0) { $fail += "bench_playnow exited $benchExit" }

# Saves: converted at boot, new sizes, backups.
$userSaves = Join-Path $bench "user\B13EBABEBABEBABE\454109EC\00000001"
foreach ($s in $seeded) {
    $file = Join-Path $userSaves "$($s.Name)\$($s.Name)"
    $after = if (Test-Path $file) { (Get-Item $file).Length } else { -1 }
    $line = Select-String -Path $log -SimpleMatch "[pwhl] $($s.Name): converted" | Select-Object -First 1
    $roster = Select-String -Path $log -SimpleMatch "[roster] $($s.Name):" | Select-Object -First 1
    Say ("{0}: {1:N0} -> {2:N0} bytes (want {3:N0}); {4}{5}" -f $s.Name, $s.Before, $after, $targets[$s.Kind],
         $(if ($line) { "converted" } else { "no [pwhl] line" }), $(if ($roster) { "; " + ($roster.Line -replace '^.*\[roster\] ', '') } else { "" }))
    if ($after -ne $targets[$s.Kind]) { $fail += "$($s.Name) is $after bytes, not $($targets[$s.Kind])" }
}
$backups = @(Get-ChildItem -Recurse -File (Join-Path $bench "user\save-backups") -ErrorAction SilentlyContinue)
Say "backups: $($backups.Count) in user\save-backups"

# Rules.
$ruleLines = @(Select-String -Path $log -Pattern "\[pwhl\] rule " | ForEach-Object { $_.Line -replace '^.*\[pwhl\] ', '' })
$ruleLines | Select-Object -First 40 | ForEach-Object { Say "  $_" }
$penalties = @(Select-String -Path $log -Pattern "\[3v3\] test:" | ForEach-Object { $_.Line -replace '^.*\[3v3\] ', '' })
$penalties | ForEach-Object { Say "  $_" }
# A direct penalty-handler call skips presentation. The extra shots cover a saved first attempt.
$camera = @(Select-String -Path $log -SimpleMatch "[pwhl] Jailbreak camera:")
$bench = @(Select-String -Path $log -SimpleMatch "[pwhl] Jailbreak bench:")
$goal = Select-String -Path $log -SimpleMatch "goal by away counted"
if (-not $goal) { $fail += "the test goal never counted" }
if (($Rules -band 1) -eq 0 -and ($camera.Count -or $bench.Count)) { $fail += "Jailbreak presentation with the rule off" }
if ($Rules -eq 0) {
    if ($ruleLines.Count) { $fail += "rules off, but $($ruleLines.Count) rule lines" }
} else {
    if (($Rules -band 2) -and -not ($ruleLines -match "No Escape: penalized")) { $fail += "No Escape never marked a penalty" }
    if (($Rules -band 2) -and -not ($ruleLines -match "No Escape: (lineup locked|skaters kept)")) { $fail += "No Escape never kept the skaters" }
    if ($Rules -band 1) {
        $minor = $penalties | Select-String 'minor on team 1 roster slot (\d+)' | Select-Object -First 1
        if (-not $minor) { $fail += "no away minor" }
        elseif (-not ($camera.Line -match "player $(20 + [int]$minor.Matches[0].Groups[1].Value) with ")) {
            $fail += "no Jailbreak camera on the released skater"
        }
        if ($bench.Count -ne $camera.Count) { $fail += "expected one bench request per Jailbreak camera" }
        for ($i = 0; $i -lt $camera.Count; ++$i) {
            $shot = $camera[$i]
            if ($shot.Line -notmatch 'player (\d+) with (\d+) and (\d+), scorer (\d+)' -or
                $Matches[2] -ne $Matches[4] -or $Matches[1] -eq $Matches[2] -or
                $Matches[1] -eq $Matches[3] -or $Matches[2] -eq $Matches[3]) {
                $fail += "expected the scorer to lead two distinct teammates: $($shot.Line)"
            } elseif ($i -lt $bench.Count -and ($bench[$i].LineNumber -ge $shot.LineNumber -or
                $bench[$i].Line -notmatch "script 18 for scorer $($Matches[4]) ")) {
                $fail += "wrong away bench script or scorer: $($bench[$i].Line)"
            }
        }
    }
    if (($Rules -band 1) -and -not ($ruleLines -match "Jailbreak")) { $fail += "a shorthanded goal, no Jailbreak" }
}
$errors = @(Select-String -Path $log -Pattern "\[pwhl\].*(cannot|could not)|Unhandled|fatal" | ForEach-Object Line)
$errors | Select-Object -First 10 | ForEach-Object { Say "  log: $_" }
if ($fail) { $fail | ForEach-Object { Say "FAIL: $_" }; Say "artifacts: $out"; exit 1 }
Say "PASS: $out"
exit 0
