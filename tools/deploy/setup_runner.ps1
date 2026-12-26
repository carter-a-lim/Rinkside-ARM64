# Makes this PC the release machine: installs a GitHub Actions self-hosted runner
# (label nhl-release, used by .github/workflows/release.yml) for this repository,
# saves the release settings in its .env, and starts it at every logon in this
# user's session (it publishes with this user's SSH key). Needs the GitHub CLI
# signed in with admin rights on the repository (gh auth login).
#
#   powershell -ExecutionPolicy Bypass -File tools\deploy\setup_runner.ps1
#     -DevTree      checkout holding generated\ and third_party\ (default: this repo)
#     -BasePayload  an earlier release's payload\ folder
#     -Server       server URL players use (https://<server>)
#     -Ssh          the server's SSH target the release publishes to (user@host)
#     -Key          its SSH key file (default: the SSH config's)
#     -Arm64        the Windows ARM64 release runner instead: label nhl-release-arm64,
#                   the actions-runner-win-arm64 package, task "NHL Legacy ARM64
#                   release runner", default dir actions-runner-nhl-arm64. The machine
#                   needs the ARM64 build inputs (documentation/windows-arm64.md,
#                   "Release"); -DevTree must be the ARM64 development checkout.
param(
    [string]$DevTree = "",
    [Parameter(Mandatory = $true)][string]$BasePayload,
    [Parameter(Mandatory = $true)][string]$Server,
    [Parameter(Mandatory = $true)][string]$Ssh,
    [string]$Key = "",
    [string]$Dir = "",
    [switch]$Arm64
)
$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $DevTree) { $DevTree = $repoRoot }
$label = if ($Arm64) { "nhl-release-arm64" } else { "nhl-release" }
if (-not $Dir) { $Dir = if ($Arm64) { "$HOME\actions-runner-nhl-arm64" } else { "$HOME\actions-runner-nhl" } }
$taskName = if ($Arm64) { "NHL Legacy ARM64 release runner" } else { "NHL Legacy release runner" }
$runnerName = "$env:COMPUTERNAME-$label"
if ($Arm64) {
    foreach ($p in @("$DevTree\generated", "$DevTree\third_party\rexglue-sdk\out\install\win-arm64-ffx\bin\rexruntime.dll", "C:\Program Files\LLVM\bin\clang.exe")) {
        if (-not (Test-Path $p)) { throw "the ARM64 release runner needs $p (see documentation/windows-arm64.md, 'Release')" }
    }
}
# This repository, from its origin remote ("gh repo view" may answer with the
# repository a fork was made from).
$origin = git -C $repoRoot remote get-url origin
if ($origin -notmatch 'github\.com[:/](.+?)(\.git)?$') { throw "origin is not a GitHub repository: $origin" }
$slug = $Matches[1]

# 1. The runner itself (latest release of actions/runner).
if (-not (Test-Path "$Dir\config.cmd")) {
    $rel = Invoke-RestMethod https://api.github.com/repos/actions/runner/releases/latest
    $assetPattern = if ($Arm64) { '^actions-runner-win-arm64-[\d.]+\.zip$' } else { '^actions-runner-win-x64-[\d.]+\.zip$' }
    $asset = $rel.assets | Where-Object { $_.name -match $assetPattern } | Select-Object -First 1
    if (-not $asset) { throw "no actions/runner release asset matching $assetPattern" }
    New-Item -ItemType Directory -Force $Dir | Out-Null
    $zip = Join-Path $env:TEMP $asset.name
    Invoke-WebRequest $asset.browser_download_url -OutFile $zip
    Expand-Archive $zip -DestinationPath $Dir -Force
    Remove-Item $zip
}

# 2. Register it with the repository.
$token = gh api -X POST "repos/$slug/actions/runners/registration-token" -q .token
if (-not $token) { throw "no registration token (the gh account needs admin rights on $slug)" }
Push-Location $Dir
& "$Dir\config.cmd" --unattended --replace --url "https://github.com/$slug" --token $token `
    --name $runnerName --labels $label --work _work
$failed = $LASTEXITCODE
Pop-Location
if ($failed) { throw "runner configuration failed" }

# 3. What tools\release\release.ps1 (and release_arm64.ps1) needs.
@"
NHL_DEV_TREE=$DevTree
NHL_BASE_PAYLOAD=$BasePayload
NHL_SERVER_URL=$Server
NHL_PROD_SSH=$Ssh
NHL_PROD_KEY=$Key
"@ | Set-Content -Encoding ascii "$Dir\.env"

# 4. Start it at logon, in this session (hidden), and now.
$action = New-ScheduledTaskAction -Execute "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" `
    -Argument "-WindowStyle Hidden -Command `"Set-Location '$Dir'; .\run.cmd`""
$trigger = New-ScheduledTaskTrigger -AtLogOn -User "$env:USERDOMAIN\$env:USERNAME"
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName $taskName -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null
Start-ScheduledTask -TaskName $taskName
Write-Host "Runner '$runnerName' registered for $slug and started (task '$taskName')."
