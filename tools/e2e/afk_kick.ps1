# A player away from the controller is taken out of an online match with a loss, in the modes besides HUT
# (tools\e2e\hut_afk_disconnect.ps1 has that one): online/client/match/afk_kick.cpp,
# online/rust/crates/blazeserver/src/components/afk_kick.rs. On the Rust servers and a throwaway PostgreSQL cluster:
#   mate      EASHL Drop-In, 2 against 1: Player2 is away, their teammate and the opponent play on (three_humans.ps1 -Afk 2)
#   alone     the same with Player3, alone on their team: also a win by walkover for the other two (-Afk 3)
#   versus    Ranked Versus: Player1 is away and forfeits (otp_match.ps1 -Versus -Afk)
#   shootout  Online Shootout, the same (-Shootout -Afk)
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\afk_kick.ps1 -Out <dir> -GameRoot <game> -PgBin <dir> [-Cases mate,versus]
# <Out>\summary.txt: PASS/FAIL per check, each case's own summary and screenshots in <Out>\<case>. About 5 minutes a case.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55451,
    [string]$Cases = "mate,alone,versus,shootout"
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$summary = Join-Path $Out "summary.txt"
Set-Content $summary "afk_kick.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe, cases $Cases"
$failed = 0
function Say([string]$s) { Write-Host $s; Add-Content $summary $s }
function Check([string]$what, $pass) { if (-not $pass) { $script:failed++ }; Say ("{0} {1}" -f $(if ($pass) { "PASS" } else { "FAIL" }), $what) }
function Sql([string]$db, [string]$sql) {
    $o = $sql | & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d $db -v ON_ERROR_STOP=1 -tA -q
    if ($LASTEXITCODE) { throw "psql failed" }
    (@($o) -join " ").Trim()
}
$lock = & (Join-Path $PSScriptRoot "rig\default_lock.ps1")
$pg = Join-Path $Out "pg"
$pgStarted = $false
try {
    if (Test-Path $pg) { throw "$pg exists: give an empty -Out" }
    & (Join-Path $PgBin "initdb.exe") -D $pg -U postgres -A trust -E UTF8 --no-sync *> (Join-Path $Out "initdb.log")
    Start-Process (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList "start -D `"$pg`" -l `"$Out\pg.log`" -o `"-p $PgPort -h 127.0.0.1 -F`""
    $pgStarted = $true
    for ($i = 0; $i -lt 60; $i++) { & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null; if ($LASTEXITCODE -eq 0) { break }; Start-Sleep -Milliseconds 500 }
    # Another server on the port (left by a killed run) would answer in this one's place.
    if (-not (Test-Path "$pg\postmaster.pid")) { $pgStarted = $false; throw "PostgreSQL did not start: is port $PgPort taken? ($Out\pg.log)" }
    $env:RINKSIDE_SERVERS = "rust"; $env:NHL_TEST_LIGHT = "1"; $env:NHL_MUTE = "1"
    foreach ($case in $Cases -split ",") {
        $dir = Join-Path $Out $case
        $db = "afk_$case"
        & (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres $db
        $conn = "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=$db"
        Say "== $case"
        $rig, $rest = switch ($case) {
            "mate" { "three_humans.ps1", "-Afk", "2" }
            "alone" { "three_humans.ps1", "-Afk", "3" }
            "versus" { "otp_match.ps1", "-Versus", "-Afk" }
            "shootout" { "otp_match.ps1", "-Shootout", "-Afk" }
            default { throw "no case $case" }
        }
        # -Lock given: under "powershell -File" the rigs' own default finds no $PSScriptRoot. A line on stderr is no failure here.
        $ErrorActionPreference = "Continue"
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot $rig) -Out $dir -Exe $Exe -GameRoot $GameRoot -Database $conn -Lock $lock @rest *> (Join-Path $Out "$case.log")
        $ErrorActionPreference = "Stop"
        $lines = @(Get-Content (Join-Path $dir "summary.txt") -ErrorAction SilentlyContinue)
        foreach ($l in $lines) { if ($l -match "^FAIL|FAILED|stopped:") { Say "  $l" } }
        Check "${case}: the rig's own checks" (($lines -match "^(PASS|FAIL) ") -and -not ($lines -match "^FAIL|FAILED|stopped:"))
        if ($case -in "mate", "alone") {
            $away = if ($case -eq "mate") { "Player2" } else { "Player3" }
            # LW is post 3, C is 4 (three_humans.ps1's lineup).
            $post = if ($case -eq "mate") { 3 } else { 4 }
            $rows = Sql $db "SELECT string_agg(k.name || ':' || a.post || ':' || (a.game_id IN (SELECT game_id FROM eashl_games)), ' ') FROM afk_losses a JOIN known_users k ON k.blaze_id = a.user_id"
            Check "${case}: one loss kept, $away's at post $post, in a game the EASHL stats count ($rows)" ($rows -eq "${away}:${post}:true")
            $won = Sql $db "SELECT string_agg(k.name, ' ' ORDER BY k.name) FROM eashl_walkovers w JOIN known_users k ON k.blaze_id = w.user_id"
            Check "${case}: walkover wins ($won)" ($won -eq $(if ($case -eq "alone") { "Player1 Player2" } else { "" }))
        }
    }
} catch { $failed++; Say "FAIL $($_.Exception.Message)" } finally {
    $ErrorActionPreference = "Continue"
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    if ($pgStarted) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m immediate *> $null }
    Remove-Item Env:NHL_AFK_SECONDS -ErrorAction SilentlyContinue
}
Say $(if ($failed) { "FAILED: $failed" } else { "ALL PASS" })
exit [int]($failed -gt 0)
