# Coins earned in another mode reach the HUT club through the main menu's Redeem Coins
# (tools/content/ui_patch.py PUCK_REDEMPTION and redeem_on_menu). End to end on this PC:
#   1. a light game folder of its own (out\redeem-game: links for what the game only reads, a real _mods with the
#      menus as this checkout patches them), a throwaway PostgreSQL cluster, the local servers, one light copy
#   2. a whole Play Now game (forced goal, short periods): Game Awards pays coins into the save
#   3. main menu, X (Redeem Coins), Redeem Coins: the club is made, and with no further menu choice the server pays
#      exactly what the game had, once, the popup says so and the hub's balance is right in the database
#   4. the copy restarts: X opens nothing any more (the emptied balance was saved)
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\hut_redeem_coins.ps1 -Out <empty dir> -GameRoot <game> -PgBin <dir>
#   -Stock    the menus as the game shipped them, without the two patches: step 3 must FAIL (the bug)
# <Out>\summary.txt: PASS/FAIL per check; screenshots and logs beside. About 5 minutes.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$PgBin = $env:PG_BIN,
    [int]$PgPort = 55453,
    [switch]$Stock
)
$ErrorActionPreference = "Stop"
$PgBin = & "$PSScriptRoot\..\tests\postgres_bin.ps1" -PgBin $PgBin
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$GameRoot = (Resolve-Path $GameRoot).Path
$p1 = Join-Path $repo "out\online-local\p1"
$log = Join-Path $p1 "nhllegacy_p1.log"
$blazeLog = Join-Path $repo "out\online-test\blaze\blaze.log"
if (Get-Process nhllegacy -ErrorAction SilentlyContinue) { throw "a game is open: close it first" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$pg = Join-Path $Out "pg"
if (Test-Path $pg) { throw "$pg exists: give an empty -Out" }
$summary = Join-Path $Out "summary.txt"
Set-Content $summary "hut_redeem_coins.ps1 at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), exe $Exe$(if ($Stock) { ', stock menus' })"
$failed = 0
function Say([string]$s) { Write-Host $s; Add-Content $summary $s }
function Check([string]$what, $pass) { if (-not $pass) { $script:failed++ }; Say ("{0} {1}" -f $(if ($pass) { "PASS" } else { "FAIL" }), $what) }
function ReadShared([string]$path) {
    if (-not (Test-Path $path)) { return "" }
    $fs = [IO.File]::Open($path, "Open", "Read", "ReadWrite, Delete")
    try { (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() }
}
function Send([string[]]$cmds) {
    Set-Content -Encoding ascii (Join-Path $p1 "pad.tmp") $cmds
    for ($try = 1; ; $try++) {
        try { Move-Item -Force (Join-Path $p1 "pad.tmp") (Join-Path $p1 "pad.txt"); return }
        catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 100 }
    }
}
# Pad commands, then a screenshot.
function Step([string]$name, [string]$keys) {
    $png = Join-Path $p1 "$name.png"
    Remove-Item $png -ErrorAction SilentlyContinue
    Send (@($keys -split ";" | ForEach-Object { $_.Trim() }) + "shot $name")
    for ($i = 0; $i -lt 240 -and -not (Test-Path $png); $i++) { Start-Sleep -Milliseconds 500 }
    if (-not (Test-Path $png)) { throw "no screenshot at $name" }
    Start-Sleep -Milliseconds 300
    Copy-Item $png $Out
}
# Waits for $pattern in what the file says after character $from; A now and then with -Advance.
function WaitFor([string]$what, [string]$file, [string]$pattern, [int]$seconds, [int]$from = 0, [switch]$Advance) {
    $end = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $end) {
        if (-not (Get-Process nhllegacy -ErrorAction SilentlyContinue)) { throw "the game is gone while waiting for $what" }
        $text = ReadShared $file
        if ($text.Length -gt $from -and $text.Substring($from) -match $pattern) { return $true }
        if ($Advance -and -not (Test-Path (Join-Path $p1 "pad.txt"))) { Send @("A", "wait 2500") }
        Start-Sleep -Milliseconds 700
    }
    Say "no $what after $seconds s"
    return $false
}
# _compiled and the archives are links into -GameRoot (only read); _mods is real: copies, then this checkout's menus.
$game = Join-Path $repo "out\redeem-game"
function MakeGame {
    New-Item -ItemType Directory -Force $game | Out-Null
    foreach ($e in Get-ChildItem -Force $GameRoot) {
        if ($e.Name -eq "_mods" -or (Test-Path -LiteralPath (Join-Path $game $e.Name))) { continue }
        if ($e.PSIsContainer) { New-Item -ItemType Junction -Path $game -Name $e.Name -Target $e.FullName | Out-Null }
        else { New-Item -ItemType HardLink -Path $game -Name $e.Name -Target $e.FullName | Out-Null }
    }
    $mods = Join-Path $game "_mods"
    if ((Test-Path $mods) -and ((Get-Item -Force $mods).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "$mods is a link: remove it" }
    New-Item -ItemType Directory -Force $mods | Out-Null
    foreach ($d in "fe", "db") {
        robocopy (Join-Path $GameRoot "_mods\$d") (Join-Path $mods $d) /MIR /NJH /NJS /NDL /NFL /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "copying _mods\$d failed ($LASTEXITCODE)" }
    }
    @"
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import ui_patch
game, stock = pathlib.Path(sys.argv[2]), sys.argv[3] == "stock"
for path, patch, _ in ui_patch.PATCHES:
    if path in (ui_patch.FUT_MENU, ui_patch.PUCK_REDEMPTION):
        target = game / "_mods" / path
        target.parent.mkdir(parents=True, exist_ok=True)
        raw = (game / "_compiled" / path).read_bytes()
        target.write_bytes(raw if stock else patch(raw)[0])
"@ | Set-Content -Encoding ascii (Join-Path $Out "patch_menus.py")
    py (Join-Path $Out "patch_menus.py") (Join-Path $repo "tools\content") $game $(if ($Stock) { "stock" } else { "patched" })
    if ($LASTEXITCODE) { throw "patching the menus failed" }
}
$start = @{ Exe = $Exe; GameRoot = $game; Count = 1; Database = "Host=127.0.0.1;Port=$PgPort;Username=postgres;Database=rinkside" }
$callout = "SetRedeemableCalloutVisible : (true|false)"
# X on the main menu: the Redeem Coins screen opens only with coins in the save (the callout trace is no proof: it
# says true at 0 coins too).
function RedeemOpens([string]$shot) {
    $from = (ReadShared $log).Length
    Step $shot "X;wait 4000"
    return (ReadShared $log).Substring($from) -match "PuckRedemptionScreen\] initData"
}
function ToMenu { if (-not (WaitFor "main menu" $log "mainMenuItems[\s\S]*$callout" 90)) { throw "no main menu" }; Start-Sleep 4 }

$pgStarted = $false
try {
    MakeGame
    & (Join-Path $PgBin "initdb.exe") -D $pg -U postgres -A trust -E UTF8 --no-sync *> (Join-Path $Out "initdb.log")
    Start-Process (Join-Path $PgBin "pg_ctl.exe") -WindowStyle Hidden -ArgumentList "start -D `"$pg`" -l `"$Out\pg.log`" -o `"-p $PgPort -h 127.0.0.1 -F`""
    $pgStarted = $true
    for ($i = 0; $i -lt 60; $i++) { & (Join-Path $PgBin "pg_isready.exe") -h 127.0.0.1 -p $PgPort *> $null; if ($LASTEXITCODE -eq 0) { break }; Start-Sleep -Milliseconds 500 }
    & (Join-Path $PgBin "createdb.exe") -h 127.0.0.1 -p $PgPort -U postgres rinkside
    $env:RINKSIDE_SERVERS = "rust"; $env:NHL_TEST_LIGHT = "1"; $env:NHL_MUTE = "1"; $env:NHL_APT_TRACE = "1"
    $env:NHL_TEST_EVENTS = "60:goal:home;200:end"
    $env:RINKSIDE_RIG_ARGS = "--window_width 640 --window_height 360 --audio_mute"
    Remove-Item $log -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot "online_test.ps1") @start *> (Join-Path $Out "start1.log")
    ToMenu
    Step "1_menu" "wait 10000"
    Check "X opens nothing: no coins from an earlier run" (-not (RedeemOpens "1_no_coins"))

    Step "2_play_now" "A;wait 5000;A;wait 9000"
    Step "3_jerseys" "LEFT;wait 600;LEFT;wait 600;RIGHT;wait 600;RIGHT;wait 1000;A;wait 10000"
    Step "4_match" "A;wait 15000;A;wait 20000;START;wait 9000"
    if (-not (WaitFor "Game Awards" $log "awarded: initTable" 240 -Advance)) { throw "the game never reached Game Awards" }
    Step "5_awards" "wait 2500"
    Step "6_main_menu" "A;wait 4000;UP;wait 700;A;wait 2500;UP;wait 500;A;wait 16000"
    $from = (ReadShared $log).Length
    Check "with the Play Now game's coins X opens the Redeem Coins screen" (RedeemOpens "7_redeem_screen")
    Step "8_into_hut" "A;wait 15000"
    Step "9_club" "A;wait 7000;A;wait 4000;UP;wait 500;A;wait 15000"   # name the club, Yes, the starter pack
    Step "10_hub" "A;wait 8000;A;wait 7000"                            # keep the pack, close the daily reward
    $paid = WaitFor "coins paid" $blazeLog "earned \d+ outside HUT: \d+ coins paid" 15
    Step "11_paid" "wait 1000"
    $claims = @([regex]::Matches((ReadShared $blazeLog), "earned (\d+) outside HUT: (\d+) coins paid"))
    Check "entering HUT from Redeem Coins pays the coins by itself$(if ($claims.Count) { ": $($claims[0].Value)" })" $paid
    if ($paid) {
        Check "all of them, once" ($claims.Count -eq 1 -and [int]$claims[0].Groups[1].Value -gt 0 -and $claims[0].Groups[1].Value -eq $claims[0].Groups[2].Value)
        Check "the game says they were granted" ((ReadShared $log).Substring($from) -match "HUT_PERSISTENCE_DATA_POPUP[\s\S]*?Coins have been granted")
        Step "12_hub_after" "A;wait 9000"
        $coins = & (Join-Path $PgBin "psql.exe") -h 127.0.0.1 -p $PgPort -U postgres -d rinkside -tA -c "SELECT pucks FROM hut_general_info"
        Say "the club's coins in the database: $coins"
        Check "the club has its 1,250 first coins and these" ([int]"$coins" -eq 1250 + [int]$claims[0].Groups[2].Value)

        $from = (ReadShared $log).Length
        Step "12_left_hut" "B;wait 3000;UP;wait 500;A;wait 12000"
        if (WaitFor "main menu after HUT" $log "loadMenuData mainMenuItems" 30 $from) {
            Start-Sleep 4
            Check "back on the main menu X opens nothing: no second claim" (-not (RedeemOpens "12_menu_after_hut"))
        } else { Check "HUT is left for the main menu" $false }

        Copy-Item $log (Join-Path $Out "nhllegacy_first.log")
        & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
        Remove-Item $log -ErrorAction SilentlyContinue
        & (Join-Path $PSScriptRoot "online_test.ps1") @start -Keep *> (Join-Path $Out "start2.log")
        ToMenu
        Step "13_menu" "wait 10000"   # the sign-in's own popup is gone: X reaches the menu
        Check "after a restart X opens nothing: the coins are spent" (-not (RedeemOpens "13_restarted"))
    }
} catch {
    Say "FAIL $($_.Exception.Message)"; $failed++
} finally {
    & (Join-Path $PSScriptRoot "online_test.ps1") -Stop *> $null
    Copy-Item $log, $blazeLog $Out -ErrorAction SilentlyContinue
    if ($pgStarted) { & (Join-Path $PgBin "pg_ctl.exe") stop -D $pg -m fast *> $null }
}
Say "result: $(if ($failed) { "FAIL ($failed)" } else { 'PASS' })"
exit $(if ($failed) { 1 } else { 0 })
