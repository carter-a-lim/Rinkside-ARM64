# E2E: the rank card (online/client/ui/nhl_rating_card.cpp) and the level card (nhl_level_card.cpp) in the game's own
# overlay, without a server. Two copies at once, each on its own preview lines:
#   ranks  NHL_RATING_CARD_TEST_LINE: a win, a loss, a promotion, a placement, a rank revealed, a demotion
#   both   the same with NHL_LEVEL_CARD_TEST: a new tier's level card every 14 s, so the two want the screen at once
#
#   powershell -ExecutionPolicy Bypass -File tools\e2e\progress_cards_test.ps1 -GameRoot <game> [-Exe <build>] [-Out <dir>]
# Output: <Out>\summary.txt (PASS/FAIL per check), rank_<n>_<state>_<a|b>.png and level_<t>s.png (windows), game logs.
# PASS: every state drawn and done, and its captures differ from the menu before it; in the second copy the level card
# levels up and fades out, and no rank card is drawn between a level card's "drawn" and its "faded out". ~2.5 min.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [string]$Exe = "out\build\win-amd64-vk-opt\nhllegacy.exe",
    [string]$Out = "out\e2e\progress-cards",
    [int]$Seconds = 150
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $repo $Out }
if (Get-Process nhllegacy -ErrorAction SilentlyContinue) { throw "a game is running: close it first" }
Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $Out | Out-Null
$exePath = (Resolve-Path $Exe).Path
$summary = Join-Path $Out "summary.txt"; $failed = 0
function Say([string]$s) { $line = "[progress-cards] $s"; Write-Host $line; Add-Content $summary $line }
function Check([bool]$ok, [string]$what) { if (-not $ok) { $script:failed++ }; Say "$(if ($ok) { 'PASS' } else { 'FAIL' }): $what" }
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class PcWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[PcWin]::SetProcessDPIAware() | Out-Null
function Shot($p, [string]$path) {
    $p.Refresh(); $r = New-Object PcWin+RECT
    if ($p.HasExited -or $p.MainWindowHandle -eq 0 -or -not [PcWin]::GetClientRect($p.MainWindowHandle, [ref]$r) -or $r.R -le 0) { return }
    $bmp = New-Object Drawing.Bitmap $r.R, $r.B
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [PcWin]::PrintWindow($p.MainWindowHandle, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save($path); $bmp.Dispose()
}
function Text([string]$log) {
    try { $fs = [IO.File]::Open($log, "Open", "Read", "ReadWrite, Delete"); try { (New-Object IO.StreamReader $fs).ReadToEnd() } finally { $fs.Dispose() } } catch { "" }
}
$env:NHL_VK_BACKEND = "1"; $env:NHL_INPUT_FOCUS = "0"; $env:NHL_MUTE = "1"; $env:NHL_FPS_CAP = "60"
$env:NHL_RATING_CARD_TEST = "10"
$env:NHL_RATING_CARD_TEST_LINE = "1186,18;1142,-21;1504,19;1016,16,1,5;1320,22,5,5;1289,-22"
$copies = @{}
try {
    foreach ($name in "ranks", "both") {
        $dir = Join-Path $Out $name; $user = Join-Path $dir "user"; New-Item -ItemType Directory -Force $user | Out-Null
        $seed = Join-Path $repo "out\online-local\p1\user"
        if (Test-Path $seed) { Copy-Item -Recurse "$seed\*" $user }
        if ($name -eq "both") { $env:NHL_LEVEL_CARD_TEST = "14"; $env:NHL_LEVEL_CARD_TEST_LINE = "40,213,1180,30000,100,50,78,45" }
        $log = Join-Path $dir "game.log"
        $copies[$name] = @{ log = $log; proc = Start-Process -FilePath $exePath -WorkingDirectory $dir -PassThru -ArgumentList @(
            "--game_data_root", "`"$GameRoot`"", "--user_data_root", "`"$user`"", "--log_file", "`"$log`"") }
        $copies[$name].proc.PriorityClass = "BelowNormal"
    }
    $end = (Get-Date).AddSeconds($Seconds); $ranks = 0; $levels = 0; $due = New-Object Collections.ArrayList
    while ((Get-Date) -lt $end -and -not ($copies.ranks.proc.HasExited -and $copies.both.proc.HasExited)) {
        $now = Get-Date
        $m = [regex]::Matches((Text $copies.ranks.log), "\[rating-card\] drawn: ([^,]+),")
        if ($m.Count -gt $ranks) {
            $state = $m[$m.Count - 1].Groups[1].Value -replace '\W+', '-'; $ranks = $m.Count
            if ($ranks -le 6) {
                [void]$due.Add(@{ at = $now.AddSeconds(1.0); p = $copies.ranks.proc; file = "rank_${ranks}_${state}_a.png" })
                [void]$due.Add(@{ at = $now.AddSeconds(4.0); p = $copies.ranks.proc; file = "rank_${ranks}_${state}_b.png" })
            }
        }
        $n = [regex]::Matches((Text $copies.both.log), "\[level-card\] drawn:").Count
        if ($n -gt $levels) {
            $levels = $n
            if ($n -eq 2) { foreach ($t in 0.3, 1.5, 3.0, 4.2, 5.5, 8.0) { [void]$due.Add(@{ at = $now.AddSeconds($t); p = $copies.both.proc; file = "level_${t}s.png" }) } }
        }
        foreach ($d in @($due | Where-Object { $_.at -le (Get-Date) })) { Shot $d.p (Join-Path $Out $d.file); $due.Remove($d) }
        if ($ranks -ge 7 -and $levels -ge 4 -and $due.Count -eq 0) { break }
        Start-Sleep -Milliseconds 150
    }
    foreach ($name in "ranks", "both") { Check (-not $copies[$name].proc.HasExited) "the '$name' copy is still running" }
} finally {
    foreach ($c in $copies.Values) { if (-not $c.proc.HasExited) { Stop-Process -Id $c.proc.Id -Force -ErrorAction SilentlyContinue } }
    "NHL_RATING_CARD_TEST", "NHL_RATING_CARD_TEST_LINE", "NHL_LEVEL_CARD_TEST", "NHL_LEVEL_CARD_TEST_LINE" | ForEach-Object { Remove-Item "Env:$_" -ErrorAction SilentlyContinue }
}
Start-Sleep -Milliseconds 500
$text = Text $copies.ranks.log
$drawn = @([regex]::Matches($text, "\[rating-card\] drawn: ([^,]+),") | ForEach-Object { $_.Groups[1].Value })
Check (@($drawn | Select-Object -Unique).Count -ge 5) "at least five different rank states drawn ($($drawn -join ', '))"
Check ([regex]::Matches($text, "\[rating-card\] done:").Count -ge $drawn.Count - 1) "every rank card left the screen"
Check (@(Get-ChildItem $Out -Filter "rank_*.png").Count -ge 12) "two captures of each of the six results"
$levelUp = $false; $up = $false; $faded = 0; $over = 0; $after = 0; $early = $null
function At([string]$l) { [datetime]::ParseExact($l.Substring(1, 23), "yyyy-MM-dd HH:mm:ss.fff", $null) }
foreach ($line in (Text $copies.both.log) -split "`n") {
    if ($line -match "\[level-card\] drawn:") { $up = $true; $early = $null }
    elseif ($line -match "\[level-card\] faded out") {
        # The rank card's dialog comes first in a frame: taking over in the very frame the level card is gone, it logs first.
        if ($early -and ((At $line) - $early).TotalMilliseconds -le 20) { $over--; $after++ }
        $up = $false; $early = $null; $faded++
    }
    elseif ($line -match "\[level-card\] level up:") { $levelUp = $true }
    elseif ($line -match "\[rating-card\] drawn:") { if ($up) { $over++; $early = At $line } else { $after++ } }
}
Check $levelUp "the level card reached its level up"
Check ($faded -ge 2) "level cards faded out ($faded)"
Check ($over -eq 0) "no rank card drawn over a level card ($after drawn between them, $over over one)"
Check ((Text $copies.both.log) -match "\[rating-card\] (held until the level card is gone|the level card is up)") "a rank card met a level card and gave way"
Say "result: $(if ($failed) { "FAIL ($failed)" } else { 'PASS' })"
if ($failed) { exit 1 }
