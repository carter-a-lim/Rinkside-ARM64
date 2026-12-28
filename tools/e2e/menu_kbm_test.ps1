# E2E: keyboard and mouse in the menus (shared/input/menu_kbm.h). Boots a light copy of a build with NO
# scripted pad, brings its window to the front and sends real key and mouse events (SendInput):
# K (any key: PRESS START takes any button) past the title, Space (A) through the first-run screens, then Down / S, the mouse
# wheel, Esc, right and left click. Each must reach the game as controller 1's buttons
# ("[menu-kbm] controller 1 gets buttons=XXXX", NHL_MENU_KBM_LOG=1), the menu must move (the
# screenshots before and after Down differ), and the game must not end.
# The window takes the foreground for about two minutes: don't type meanwhile.
#   powershell -ExecutionPolicy Bypass -File tools\e2e\menu_kbm_test.ps1 -GameRoot <game dir> -Dir <run dir>
#     -Exe <path>    build to test (default: the dev build)
#     -BootSec <s>   wait before the first key (default 45)
# Writes <Dir>\result.txt (PASS/FAIL per check, RESULT), <Dir>\game.log and <Dir>\NN_<step>.png.
param(
    [Parameter(Mandatory = $true)][string]$GameRoot,
    [Parameter(Mandatory = $true)][string]$Dir,
    [string]$Exe = "out\build\win-amd64-vk-ffx\nhllegacy.exe",
    [int]$BootSec = 45
)
if (-not $env:NHL_MUTE) { $env:NHL_MUTE = "1" }   # test copies stay silent (NHL_MUTE=0 to hear them)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$exePath = if ([IO.Path]::IsPathRooted($Exe)) { $Exe } else { Join-Path $repo $Exe }
New-Item -ItemType Directory -Force $Dir, (Join-Path $Dir "cache"), (Join-Path $Dir "user") | Out-Null
$Dir = (Resolve-Path $Dir).Path
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public class KbmW {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, UIntPtr extra);
}
'@
$results = @()
function Step([string]$name, [bool]$ok) { $script:results += "$(if ($ok) {'PASS'} else {'FAIL'})  $name"; Write-Host $script:results[-1] }
function ReadLog([string]$log) {
    if (-not (Test-Path $log)) { return "" }
    $f = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite')
    try { return (New-Object IO.StreamReader($f)).ReadToEnd() } finally { $f.Close() }
}
$log = Join-Path $Dir "game.log"; Remove-Item $log -ErrorAction SilentlyContinue
$env:NHL_VK_BACKEND = "1"; $env:NHL_MENU_KBM_LOG = "1"
Remove-Item Env:NHL_DEV_PAD -ErrorAction SilentlyContinue
$p = Start-Process -FilePath $exePath -WorkingDirectory $Dir -PassThru -ArgumentList @(
    "--game_data_root", "`"$GameRoot`"", "--user_data_root", "`"$Dir\user`"",
    "--cache_root", "`"$Dir\cache`"", "--log_file", "`"$log`"")
$shot = 0
function Hwnd { $p.Refresh(); return $p.MainWindowHandle }
function Snap([string]$name) {
    $h = Hwnd; $r = New-Object KbmW+RECT; [KbmW]::GetWindowRect($h, [ref]$r) | Out-Null
    $w = $r.R - $r.L; $hh = $r.B - $r.T
    if ($w -lt 200) { return $null }
    $bmp = New-Object System.Drawing.Bitmap($w, $hh)
    $g = [System.Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc(); [KbmW]::PrintWindow($h, $dc, 2) | Out-Null; $g.ReleaseHdc($dc); $g.Dispose()
    $script:shot++; $file = Join-Path $Dir ("{0:00}_{1}.png" -f $script:shot, $name); $bmp.Save($file); $bmp.Dispose()
    return $file
}
function Front { [KbmW]::SetForegroundWindow((Hwnd)) | Out-Null; Start-Sleep -Milliseconds 300 }
function Key([byte]$vk, [int]$holdMs = 250) {
    Front; $scan = [byte][KbmW]::MapVirtualKey($vk, 0)
    [KbmW]::keybd_event($vk, $scan, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds $holdMs
    [KbmW]::keybd_event($vk, $scan, 2, [UIntPtr]::Zero); Start-Sleep -Milliseconds 700
}
function Center {
    $h = Hwnd; $r = New-Object KbmW+RECT; [KbmW]::GetClientRect($h, [ref]$r) | Out-Null
    $pt = New-Object KbmW+POINT; $pt.X = [int]($r.R / 2); $pt.Y = [int]($r.B / 2); [KbmW]::ClientToScreen($h, [ref]$pt) | Out-Null
    [KbmW]::SetCursorPos($pt.X, $pt.Y) | Out-Null
}
function Mouse([uint32]$down, [uint32]$up) { Front; Center; Start-Sleep -Milliseconds 200; [KbmW]::mouse_event($down, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 120; [KbmW]::mouse_event($up, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 700 }
function Wheel([int]$notches) { Front; Center; Start-Sleep -Milliseconds 200; [KbmW]::mouse_event(0x0800, 0, 0, 120 * $notches, [UIntPtr]::Zero); Start-Sleep -Milliseconds 900 }
function Got([string]$hex) { return (ReadLog $log) -match "\[menu-kbm\] controller 1 gets buttons=$hex from the keyboard/mouse" }
# How many of the screens' sample points (every 8th pixel) differ: blinking "PRESS START" text is
# a few hundred, a new screen many thousands.
function ShotDiff([string]$a, [string]$b) {
    if (-not $a -or -not $b) { return 0 }
    $x = [System.Drawing.Bitmap]::FromFile($a); $y = [System.Drawing.Bitmap]::FromFile($b); $diff = 0
    try { for ($i = 0; $i -lt $x.Width; $i += 8) { for ($j = 0; $j -lt $x.Height; $j += 8) { if ($x.GetPixel($i, $j) -ne $y.GetPixel($i, $j)) { $diff++ } } } }
    finally { $x.Dispose(); $y.Dispose() }
    return $diff
}
try {
    Start-Sleep $BootSec
    Snap "boot" | Out-Null
    Key 0x4B; Start-Sleep 3; Snap "k-start" | Out-Null            # K: PRESS START takes any key
    $text = ReadLog $log
    # A fresh profile can still be leaving the language picker when the first K arrives.
    # Wait for the title transition before testing menu-only bindings.
    $titleDeadline = (Get-Date).AddSeconds(30)
    while ((ReadLog $log) -notmatch '\[menu-kbm\] PRESS START left' -and (Get-Date) -lt $titleDeadline) {
        Key 0x4B; Start-Sleep 3
    }
    $text = ReadLog $log
    Step "the title screen was seen (PRESS START: any button starts)" ($text -match "\[menu-kbm\] PRESS START: any button starts")
    # Title preload (NHL_TITLE_PRELOAD, on by default): the title takes START for controller 1
    # by itself and K, the first press, only reveals the menu. Off: K reaches it as Start.
    if ($text -match "\[menu-kbm\] title preload: START for controller 1") {
        Step "K (not a mapped key) is the preload's first press" ($text -match "\[menu-kbm\] title preload: first press")
    } else {
        Step "K (not a mapped key) reaches the game as Start (0010) on the title" (Got "0010")
    }
    Step "K took the game past PRESS START" ($text -match "\[menu-kbm\] PRESS START left")
    $beforeEnter = (ReadLog $log).Length
    Key 0x0D; Snap "enter-no-confirm" | Out-Null
    $enterLog = (ReadLog $log).Substring($beforeEnter)
    Step "Enter does not reach the game as A (reserved for chat)" ($enterLog -notmatch '\[menu-kbm\] controller 1 gets buttons=1000')
    Key 0x1B  # close chat if this copy has a chat room available
    Key 0x20; Start-Sleep 4; Snap "space-a" | Out-Null            # Space = A
    Step "Space reaches the game as A (1000)" (Got "1000")
    Key 0x20; Start-Sleep 6
    $before = Snap "menu"
    $d = ShotDiff (Join-Path $Dir "01_boot.png") $before
    Step "the keys took the game past the title screen ($d sample points differ)" ($d -gt 3000)
    Key 0x28; Start-Sleep 2; $afterDown = Snap "down"             # Down arrow
    Step "Down arrow reaches the game as d-pad down (0002)" (Got "0002")
    $d = ShotDiff $before $afterDown
    Step "the menu moved on Down ($d sample points differ)" ($d -gt 150)
    Key 0x57; Start-Sleep 2; $up = Snap "w-up"                    # W = up
    Step "W reaches the game as d-pad up (0001)" (Got "0001")
    Wheel -1; Start-Sleep 1; $wheel = Snap "wheel-down"
    $d = ShotDiff $up $wheel
    Step "mouse wheel down moved the menu ($d sample points differ)" ($d -gt 150)
    Key 0x31; Key 0x33                                            # 1 / 3 = LT / RT
    $text = ReadLog $log
    Step "1 reaches the game as the left trigger" ($text -match "\[menu-kbm\] controller 1 gets lt=255 rt=0 from")
    Step "3 reaches the game as the right trigger" ($text -match "\[menu-kbm\] controller 1 gets lt=0 rt=255 from")
    Mouse 0x0008 0x0010; Start-Sleep 3; Snap "right-click" | Out-Null   # right click = B
    Step "right click reaches the game as B (2000)" (Got "2000")
    Mouse 0x0002 0x0004; Start-Sleep 3; Snap "left-click" | Out-Null    # left click = A
    Key 0x1B; Start-Sleep 3; Snap "esc" | Out-Null                # Esc = B
    $text = ReadLog $log
    Step "no fatal" ($text -notmatch "\[FATAL\]")
    Step "the game is still running" (-not $p.HasExited)
} finally {
    if (-not $p.HasExited) { $p.Kill(); $p.WaitForExit(10000) | Out-Null }
    Remove-Item Env:NHL_MENU_KBM_LOG -ErrorAction SilentlyContinue
}
$results += "RESULT $(if ($results -match '^FAIL') { 'FAIL' } else { 'PASS' })"
$results | Set-Content (Join-Path $Dir "result.txt")
Write-Host $results[-1]
