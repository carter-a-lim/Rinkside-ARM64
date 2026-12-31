# One-command same-PC online test: a fresh match server, the Blaze server and two
# game copies (tools\e2e\online_local.ps1) signed in as Player1 / Player2, with those
# accounts created on the match server so results, ranks and gamertag tags work.
#
# Usage (from the repo root):
#   powershell -ExecutionPolicy Bypass -File tools\e2e\online_test.ps1
#   -Role1 / -Role2 <dev|donator>   give Player1 / Player2 a gamertag role
#   -Rating1 / -Rating2 <elo>       start them at this rating, already placed
#   -Count <2..12>                  game copies (Player1..PlayerN), default 2
#   -Database <conn>                the Blaze server's PostgreSQL (EASHL clubs, HUT), e.g.
#                                   "Host=127.0.0.1;Port=5433;Username=postgres;Database=rinkside"
#   -Server <ipv4>                  the address the games reach the Blaze server at (a test proxy)
#   -Tunnel                         peer traffic, friends and invites through the match
#                                   server's game tunnel, as online (UDP 47801)
#   -Otp                            also run the dedicated game servers (Online Team Play,
#                                   EASHL drop-in: online/zamboni) on this PC
#   -VersusRelay                    with -Otp: Versus and HUT on the dedicated game server too
#                                   (VersusOnGameServer, now the server default; copies repeat by default)
#   -GameRoot <dir>                 game files (default: the dev build's game\)
#   -Exe <path>                     the game program, relative to the repo (default: the dev build)
#   -Updates <dir> -Release <ver>   online only on the newest release: the match server reads
#                                   <dir>\manifest.json (and linux\manifest.json) as on the
#                                   server, and the tickets (-Tunnel) say they are <ver>
#   -GmcTemplate <file>             GM Connected's league template (tools/content/gmc_template.py;
#                                   default out\gmc-template.json.gz when it is there)
#   -BlazeApi                       the Blaze server's keyed HTTP API (ObserverKey, as online) and the
#                                   match server's --blaze-api to it: watcher lists and the lobby
#                                   player card's EASHL line (/api/players/<name>/otp)
#   -Keep                           keep the previous run's match server database
#   -Stop                           stop the servers and games of a previous run
#   -Slots                          blue/green, as production after it: a redirector-only Blaze
#                                   (42124, following out\online-test\active-slot), Blaze slot a
#                                   (out\online-test\blaze, core 16767, drain file blaze\drain),
#                                   and the match server as --role api plus a --role tunnel process
#   -StartSlot b                    with -Slots' other switches: start slot b (out\online-test\blaze-b,
#                                   core 16768) beside a running -Slots rig, and nothing else
#   $env:RINKSIDE_SERVERS="rust"    the Rust ports (online\rust\target\release: rinkside-match,
#                                   rinkside-blaze, its rinkside-relay) in place of the Python and C# servers
#   $env:RINKSIDE_SERVERS_SLOT_B="rust"|"csharp"  slot b's Blaze only (a switch between implementations)
#   $env:RINKSIDE_OBSERVER_ALIAS=1  Blaze gives observers index 12 (ObserverAliasSlot), so a
#                                   full lobby (Versus, HUT, 12 players) can be watched
#
# Needs: Python 3 (py), the dev build, and the Blaze server built with the .NET 8
# SDK (online\blazeserver\README.md). Everything runs under out\online-test.
param(
    [string]$Role1 = "",
    [string]$Role2 = "",
    [int]$Rating1 = 0,
    [int]$Rating2 = 0,
    [string]$GameRoot = "",
    [ValidateRange(1, 12)][int]$Count = 2,
    [switch]$Otp,
    [switch]$VersusRelay,
    [switch]$Tunnel,
    [string]$Database = "",
    [string]$Server = "",
    [string]$Exe = "",
    [string]$Updates = "",
    [string]$Release = "",
    [string]$GmcTemplate = "",
    [switch]$BlazeApi,
    [switch]$Keep,
    [switch]$Stop,
    [switch]$Slots,
    [ValidateSet("", "b")][string]$StartSlot = ""
)
if (-not $env:NHL_MUTE) { $env:NHL_MUTE = "1" }   # test copies stay silent (NHL_MUTE=0 to hear them)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$run = Join-Path $repo "out\online-test"
$pids = Join-Path $run "pids.txt"
$api = "http://127.0.0.1:8470"
$key = "online-test-key"
$blaze = Join-Path $repo "online\blazeserver\bin\Debug\net8.0\blazeserver.exe"
# $env:RINKSIDE_SERVERS = "rust": the Rust ports (online/rust, release build) in place of
# matchserver.py and blazeserver.exe, with the same flags and zamboni-config.yml; Blaze's game server
# provider (-Otp) then runs rinkside-relay from beside rinkside-blaze.exe.
$rust = $env:RINKSIDE_SERVERS -eq "rust"
$rustBin = Join-Path $repo "online\rust\target\release"
$csBlaze = $blaze
if ($rust) { $blaze = Join-Path $rustBin "rinkside-blaze.exe" }
# $env:RINKSIDE_SERVERS_SLOT_B = "rust" | "csharp": slot b (-StartSlot b) runs that Blaze, whatever slot a
# runs: a switch from one implementation to the other, as a first deploy of the Rust port would be.
$slotB = switch ($env:RINKSIDE_SERVERS_SLOT_B) { "rust" { Join-Path $rustBin "rinkside-blaze.exe" } "csharp" { $csBlaze } default { $blaze } }
$matchExe = if ($rust) { Join-Path $rustBin "rinkside-match.exe" } else { "py" }
# @(): an if returning one item would make it a string, and "+ @(...)" would glue the flags onto it.
$matchScript = @(if (-not $rust) { "`"$(Join-Path $repo 'online\matchserver\matchserver.py')`"" })
# The slots contract's ports (online/blazeserver/Slots.cs).
$slotPorts = @{ a = @{ Core = 16767; Api = 8082; Callback = 3939; Provider = 3737; From = 17600; To = 17650; Dir = "blaze" }
                b = @{ Core = 16768; Api = 8083; Callback = 3941; Provider = 3738; From = 17650; To = 17700; Dir = "blaze-b" } }

# A Blaze server in $run\<dir>, its output in blaze.log there; "" is today's single server.
function StartBlaze([string]$dir, [string]$slot, [string]$extra) {
    $p = if ($slot) { $slotPorts[$slot] } else { @{ Provider = 3737 } }
    $work = Join-Path $run $dir
    New-Item -ItemType Directory -Force $work | Out-Null
    @"
CoreServerIp: 127.0.0.1
ZamboniTopology: PeerHosted
MatchServerUrl: $api
MatchServerKey: $key
# Every test game counts for the EASHL level (the production start date may be after today).
EashlLevelSince: 2000-01-01
"@ + $(if ($BlazeApi) { "`nObserverKey: $key`nMidMatchJoins: true`n" } else { "" }) + $(if ($Database) { "`nDatabaseConnectionString: $Database`n" } else { "" }) + $(if ($Server) { "`nListenIp: 127.0.0.1`n" } else { "" }) + $(if ($Otp) { @"

StartLocalGameServerProvider: true
GameServerProviders:
  this:
    Ip: auto
    PingSitePort: 17502
    ZProtocolPort: $($p.Provider)
"@ } else { "" }) + $(if ($VersusRelay) { "`nVersusOnGameServer: true`n" } elseif ($env:RINKSIDE_VERSUS_PEER -eq "1") { "`nVersusOnGameServer: false`n" } else { "" }) + $(if ($env:RINKSIDE_OBSERVER_ALIAS -eq "1") { "`nObserverAliasSlot: true`n" } else { "" }) + $(if ($env:RINKSIDE_PEER_FAR_MS) { "`nPeerFarMs: $($env:RINKSIDE_PEER_FAR_MS)`n" } else { "" }) + $(if ($env:RINKSIDE_TEST_PING_MS) { "`nTestPingMs: $($env:RINKSIDE_TEST_PING_MS)`n" } else { "" }) + $(if ($env:RINKSIDE_PEER_FAR_MS -or $env:RINKSIDE_TEST_PING_MS) { "`n# Every copy is on this PC: no region to go by.`nPeerOnlyOutsideNorthAmerica: false`n" } else { "" }) + $(if ($env:RINKSIDE_TEST_READY_COUNTDOWN) { "`nConfig:`n  OSDK_MAX_PER_OTP_SIDE: '6'`n  OSDK_OTP_READY_COUNTDOWN_TIMER: '$($env:RINKSIDE_TEST_READY_COUNTDOWN)'`n" } else { "" }) +
    $(if ($slot) { @"

Slot: $slot
CoreServerPort: $($p.Core)
ApiServerPort: '$($p.Api)'
CoreServerZProtocolPort: $($p.Callback)
HostRedirectorInstance: false
DrainFile: '$(Join-Path $work "drain")'
"@ } else { "" }) + $extra | Set-Content -Encoding ascii (Join-Path $work "zamboni-config.yml")
    if ($slot) {
        Remove-Item (Join-Path $work "drain") -ErrorAction SilentlyContinue
        @"
MatchmakingServers: ['127.0.0.1']
PublicIp: 127.0.0.1
ZProtocolPort: $($p.Provider)
PortRangeStart: $($p.From)
PortRangeEnd: $($p.To)
"@ | Set-Content -Encoding ascii (Join-Path $work "game-server-provider-config.yml")
    }
    # The relay's TCP port, which also takes the players' faceoff checkpoints and answers the opening
    # faceoff agreement, opens only with this key, as online. Without it no copy got an agreement and
    # one whose opening checkpoint differed split from the others at puck drop.
    if ($Otp -and -not $env:NHL_DEDICATED_OBSERVER_KEY) { $env:NHL_DEDICATED_OBSERVER_KEY = $key }
    $proc = Start-Process -FilePath $(if ($slot -eq "b") { $slotB } else { $blaze }) -WorkingDirectory $work -PassThru -WindowStyle Minimized `
        -RedirectStandardOutput (Join-Path $work "blaze.log") -RedirectStandardError (Join-Path $work "blaze.err.log")
    $proc.Id | Set-Content (Join-Path $work "blaze.pid")   # otp_match.ps1 -SwitchAt reads slot a's exit code
    return $proc.Id
}

# A per-user .NET install (dotnet-install.ps1 -InstallDir ~\.dotnet) is found through DOTNET_ROOT.
$userDotnet = Join-Path $env:USERPROFILE ".dotnet"
if (-not $env:DOTNET_ROOT -and (Test-Path (Join-Path $userDotnet "dotnet.exe"))) { $env:DOTNET_ROOT = $userDotnet }

if ($StartSlot) {
    $id = StartBlaze $slotPorts[$StartSlot].Dir $StartSlot ""
    Add-Content $pids $id
    Write-Host "[online-test] slot $StartSlot started (pid $id), log $run\$($slotPorts[$StartSlot].Dir)\blaze.log"
    return
}

if (Test-Path $pids) {
    # Only processes this rig starts, and started before the list was written: after a reboot or
    # a killed rig a saved PID may belong to anything.
    $since = (Get-Item $pids).LastWriteTime
    foreach ($id in Get-Content $pids) {
        Get-Process -Id $id -ErrorAction SilentlyContinue |
            Where-Object { $_.ProcessName -in "blazeserver", "py", "python", "nhllegacy", "rinkside-blaze", "rinkside-match" -and $_.StartTime -le $since } |
            Stop-Process -ErrorAction SilentlyContinue
    }
    Remove-Item $pids
}
# "$repo\*": not the copies of a sibling checkout.
Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$repo\*" } |
    Stop-Process -ErrorAction SilentlyContinue
if ($Stop) { Write-Host "[online-test] stopped"; return }

if (-not $GameRoot) { $GameRoot = Join-Path $repo "out\build\win-amd64-vk-ffx\game" }
if (-not (Test-Path $blaze)) {
    throw "Blaze server not built: $(if ($rust) { 'cargo build --release -p rinkside-blaze -p rinkside-relay -p rinkside-match in online\rust' } else { 'dotnet build online\blazeserver' })"
}
New-Item -ItemType Directory -Force $run, (Join-Path $run "blaze") | Out-Null
$db = Join-Path $run "matchserver.db"
if (-not $Keep) { Remove-Item "$db*" -ErrorAction SilentlyContinue }
$started = @()

# 1. Match server (accounts, ranks, tags, results).
$matchArgs = $matchScript + @("--db", "`"$db`"",
    "--host", "127.0.0.1", "--server-key", $key)
if ($Updates) { $matchArgs += @("--updates", "`"$Updates`"") }
if ($Slots) { $matchArgs += @("--role", "api", "--tunnel-url", "http://127.0.0.1:47802") }
# The Blaze API of slot a (or the single server): ApiServerPort, ApiServerIdentifier nhl14; the key
# reaches the match server as RINKSIDE_OBSERVER_KEY.
if ($BlazeApi) { $matchArgs += @("--blaze-api", "http://127.0.0.1:8082/nhl14"); $env:RINKSIDE_OBSERVER_KEY = $key }
# GM Connected: the game asks for its league service on port 80 of the server (Caddy's online).
if (-not $GmcTemplate) { $GmcTemplate = Join-Path $repo "out\gmc-template.json.gz" }
if (Test-Path $GmcTemplate) {
    $matchArgs += @("--gmc-template", "`"$GmcTemplate`"", "--league-port", "80")
} else {
    Write-Host "[online-test] no GM Connected template ($GmcTemplate): GM Connected is off"
}
$match = Start-Process -FilePath $matchExe -PassThru -WindowStyle Minimized -ArgumentList $matchArgs `
    -RedirectStandardError (Join-Path $run "matchserver.log")
$started += $match.Id
if ($Slots) {
    # The UDP side apart (production's nhl-tunnel), asking the api above for tickets and presence.
    $tunnelProc = Start-Process -FilePath $matchExe -PassThru -WindowStyle Minimized -ArgumentList ($matchScript + @(
        "--role", "tunnel", "--host", "127.0.0.1",
        "--server-key", $key, "--api-url", $api)) -RedirectStandardError (Join-Path $run "tunnel.log")
    $started += $tunnelProc.Id
}
for ($i = 0; $i -lt 50; $i++) {
    try { Invoke-RestMethod "$api/api/modes" | Out-Null; break } catch { Start-Sleep -Milliseconds 200 }
}
$names = 1..$Count | ForEach-Object { "Player$_" }
foreach ($name in $names) {
    try {
        Invoke-RestMethod "$api/api/register" -Method Post -ContentType "application/json" `
            -Body (@{ username = $name; password = "online-test" } | ConvertTo-Json) | Out-Null
    } catch { if (-not $Keep) { throw } }  # kept database: the account exists
}
# Their sessions, as the launcher passes them (F1 menu, global chat).
$tokens = foreach ($name in $names) {
    (Invoke-RestMethod "$api/api/login" -Method Post -ContentType "application/json" `
        -Body (@{ username = $name; password = "online-test" } | ConvertTo-Json)).token
}
# Roles and starting ratings go straight into the test database (a placed player
# has PLACEMENT_GAMES ranked games).
$seed = @"
import sqlite3, sys
db = sqlite3.connect(sys.argv[1])
for name, role, rating in (("Player1", sys.argv[2], int(sys.argv[3])), ("Player2", sys.argv[4], int(sys.argv[5]))):
    found = db.execute("SELECT id FROM users WHERE username = ?", (name,)).fetchone()
    if not found:  # -Count 1
        continue
    uid = found[0]
    db.execute("UPDATE users SET role = ? WHERE id = ?", ("" if role == "-" else role, uid))
    if rating:
        db.execute("INSERT OR IGNORE INTO stats (user_id, rating) VALUES (?, ?)", (uid, rating))
        db.execute("UPDATE stats SET rating = ?, ranked_games = MAX(ranked_games, 5) WHERE user_id = ?", (rating, uid))
db.commit()
"@
$seedFile = Join-Path $run "seed.py"
$seed | Set-Content -Encoding ascii $seedFile  # (a multi-line -c argument doesn't survive PowerShell 5)
# "-" for no role: PowerShell 5 drops empty arguments to native commands.
py $seedFile $db ($(if ($Role1) { $Role1 } else { "-" })) $Rating1 ($(if ($Role2) { $Role2 } else { "-" })) $Rating2
if ($LASTEXITCODE -ne 0) { throw "seeding the match server database failed" }

# 2. Blaze server, reporting to that match server. With -Slots: slot a and the redirector,
# which sends every sign-in to the core port in active-slot.
if ($Slots) {
    $target = Join-Path $run "active-slot"
    "16767" | Set-Content -Encoding ascii $target
    $started += StartBlaze "blaze" "a" ""
    $started += StartBlaze "redirector" "" "`nRedirectorOnly: true`nRedirectTargetFile: '$target'`nLogLevel: Info`n"
} else {
    $started += StartBlaze "blaze" "" ""
}
Start-Sleep -Seconds 3
$started | Set-Content $pids

# 3. Two games; they look gamertag tags up on the same match server.
$env:NHL_MATCH_SERVER = $api
# Through the tunnel, each copy proves its account with a game ticket, as the launcher
# does (friends and invites need it).
$exeArgs = if ($Exe) { @{ Exe = $Exe } } else { @{} }
if ($Server) { $exeArgs.Server = $Server }
$tunnelArgs = if ($Tunnel) {
    $tickets = foreach ($token in $tokens) {
        $body = if ($Release) { @{ version = $Release; platform = "windows" } | ConvertTo-Json } else { "{}" }
        (Invoke-RestMethod "$api/api/game-ticket" -Method Post -Headers @{ Authorization = "Bearer $token" } `
            -ContentType "application/json" -Body $body).ticket
    }
    @{ Tunnel = "127.0.0.1:47801"; Tickets = ($tickets -join ",") }
} else { @{} }
& (Join-Path $PSScriptRoot "online_local.ps1") -GameRoot $GameRoot -Count $Count -DevPad -Accounts ($tokens -join ",") @tunnelArgs @exeArgs
$started += (Get-Process nhllegacy -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$repo\*" }).Id
$started | Set-Content $pids
foreach ($name in $names) {
    $p = Invoke-RestMethod "$api/api/players/$name"
    Write-Host ("[online-test] {0}: {1}, rating {2}, role '{3}', tag {4:X6}" -f $name, $p.rank, $p.rating, $p.role, $p.tag.color)
}
Write-Host "[online-test] match server $api (log $run\matchserver.log), Blaze server log in $run\blaze"
Write-Host "[online-test] scripted controllers: out\online-local\p<N>\pad.txt (shared/diagnostics/dev_pad.cpp)"
Write-Host "[online-test] stop everything: tools\e2e\online_test.ps1 -Stop"
