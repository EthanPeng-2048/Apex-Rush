# RC1 LAN dual-instance smoke (headless).
# Two processes on loopback: host opens a room, client joins by IP, both drive.
# Exit 0 = both ran the full window without crashing; logs go to lan-smoke-*.log.
#
# Usage (from repo root, after building build/apex-rush.exe):
#   pwsh -File tools/lan-smoke.ps1
#   pwsh -File tools/lan-smoke.ps1 -Seconds 20 -Room 4242

param(
    [int]$Seconds = 16,
    [int]$Room = 4242,
    # Stay clear of Windows Hyper-V/WSL UDP exclusion ranges (e.g. 51182–51481
    # on this machine — 51230/51430 fall inside and bind() fails).
    [int]$HostPort = 53010,
    [int]$ClientPort = 53020
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build/apex-rush.exe"
if (-not (Test-Path $exe)) {
    $exe = Join-Path $root "build/apex-rush.exe"
}
if (-not (Test-Path $exe)) {
    Write-Error "apex-rush.exe not found — build first (cmake --build build --target apex-rush)"
}

$logDir = Join-Path $root "build"
$hostLog = Join-Path $logDir "lan-smoke-host.log"
$clientLog = Join-Path $logDir "lan-smoke-client.log"
Remove-Item $hostLog, $clientLog -ErrorAction SilentlyContinue

$env:APEX_NET_HEADLESS = "1"

Write-Host "[lan-smoke] room=$Room hostPort=$HostPort clientPort=$ClientPort seconds=$Seconds"

$hostArgs = @(
    "--net-host", "$Room",
    "--game-port", "$HostPort",
    "--net-auto",
    "--net-seconds", "$Seconds",
    "--player", "HostA"
)
$clientArgs = @(
    "--net-join", "$Room", "127.0.0.1", "$HostPort",
    "--game-port", "$ClientPort",
    "--net-seconds", "$([Math]::Max(8, $Seconds - 3))",
    "--player", "GuestB"
)

$hostProc = Start-Process -FilePath $exe -ArgumentList $hostArgs `
    -RedirectStandardOutput $hostLog -RedirectStandardError "$hostLog.err" `
    -PassThru -NoNewWindow
# Give the host a moment to listen before the client dials.
Start-Sleep -Milliseconds 800
$clientProc = Start-Process -FilePath $exe -ArgumentList $clientArgs `
    -RedirectStandardOutput $clientLog -RedirectStandardError "$clientLog.err" `
    -PassThru -NoNewWindow

$timeoutMs = ($Seconds + 15) * 1000
$sw = [System.Diagnostics.Stopwatch]::StartNew()
while ($sw.ElapsedMilliseconds -lt $timeoutMs) {
    if ($hostProc.HasExited -and $clientProc.HasExited) { break }
    Start-Sleep -Milliseconds 200
}
if (-not $hostProc.HasExited) { $hostProc.Kill() }
if (-not $clientProc.HasExited) { $clientProc.Kill() }

$hostOut = if (Test-Path $hostLog) { Get-Content $hostLog -Raw } else { "" }
$clientOut = if (Test-Path $clientLog) { Get-Content $clientLog -Raw } else { "" }

function Test-Pattern($text, $pattern, $label) {
    if ($text -match $pattern) {
        Write-Host "[lan-smoke] PASS $label"
        return $true
    }
    Write-Host "[lan-smoke] FAIL $label"
    return $false
}

$ok = $true
$ok = (Test-Pattern $hostOut "hosting room" "host opened room") -and $ok
$ok = (Test-Pattern $clientOut "joining room" "client dialing") -and $ok
$ok = (Test-Pattern $hostOut "peer joined seat" "host saw join") -and $ok
$ok = (Test-Pattern $clientOut "race starting|LobbyChanged|joined as" "client handshake") -and $ok
# Race may start via --net-auto when lobby reaches 2.
$ok = (Test-Pattern ($hostOut + $clientOut) "race starting|fleet:|grid:" "race/fleet path") -and $ok

Write-Host "---- host tail ----"
Get-Content $hostLog -Tail 30 -ErrorAction SilentlyContinue
Write-Host "---- client tail ----"
Get-Content $clientLog -Tail 30 -ErrorAction SilentlyContinue

if ($ok) {
    Write-Host "[lan-smoke] OK"
    exit 0
}
Write-Host "[lan-smoke] FAILED — see $hostLog / $clientLog"
exit 1
