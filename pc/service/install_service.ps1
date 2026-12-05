#requires -Version 5.1
<#
Install GpsTimeSync as an NSSM-managed Windows service running as LocalSystem.

LocalSystem is required for kernel32!SetSystemTime (SE_SYSTEMTIME_NAME).
Run this script from an elevated PowerShell in the bundle root.

Examples:
  .\install_service.ps1
  .\install_service.ps1 -DisableW32Time
  .\install_service.ps1 -ServeNtp
  .\install_service.ps1 -ServeNtp -NtpUnsyncAfter 60
  .\install_service.ps1 -Reinstall -NoStart
#>
[CmdletBinding()]
param(
    [string]$ServiceName = "GpsTimeSync",
    [switch]$Reinstall,
    [switch]$NoStart,
    [switch]$DisableW32Time,
    [switch]$ServeNtp,
    [int]$NtpUnsyncAfter = 30
)

$ErrorActionPreference = "Stop"

if ($ServeNtp -and $DisableW32Time) {
    throw "Do not combine -ServeNtp with -DisableW32Time: NTP serving requires w32time."
}
if ($ServeNtp -and $NtpUnsyncAfter -le 0) {
    throw "-NtpUnsyncAfter must be > 0 seconds."
}

function Test-Admin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Invoke-Nssm {
    param([string[]]$NssmArgs)
    & $script:nssm @NssmArgs
    if ($LASTEXITCODE -ne 0) {
        throw "nssm $($NssmArgs -join ' ') failed with exit code $LASTEXITCODE"
    }
}

if (-not (Test-Admin)) {
    throw "Run this script from an elevated PowerShell (Run as Administrator)."
}

$root       = $PSScriptRoot
$python     = Join-Path $root "python\python.exe"
$app        = Join-Path $root "app\gps_timesync.py"
$nssm       = Join-Path $root "nssm\nssm.exe"
$appDir     = Join-Path $root "app"
$logDir     = Join-Path $root "logs"
$stdoutLog  = Join-Path $logDir "service-stdout.log"
$stderrLog  = Join-Path $logDir "service-stderr.log"

foreach ($path in @($python, $app, $nssm)) {
    if (-not (Test-Path -LiteralPath $path)) {
        throw "Bundle is incomplete, missing: $path"
    }
}

New-Item -ItemType Directory -Force -Path $logDir | Out-Null

$existing = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
if ($existing) {
    if (-not $Reinstall) {
        throw "Service '$ServiceName' already exists. Use -Reinstall to replace it, or run uninstall_service.ps1 first."
    }
    Write-Host "Removing existing service '$ServiceName'..."
    try { Stop-Service -Name $ServiceName -Force -ErrorAction SilentlyContinue } catch { }
    # nssm stop returns non-zero when the service is already stopped; that is fine here.
    & $nssm stop $ServiceName | Out-Null
    Invoke-Nssm @("remove", $ServiceName, "confirm")
}

if ($ServeNtp) {
    $w32 = Get-Service -Name w32time -ErrorAction SilentlyContinue
    if ($w32) {
        Write-Host "NTP serving requested: the app will configure w32time (NoSync) and UDP 123 firewall rules."
        Write-Host "w32time will be enabled/restarted by the app; do not disable it after this."
    } else {
        throw "w32time service not found; cannot enable NTP serving."
    }
} elseif ($DisableW32Time) {
    $w32 = Get-Service -Name w32time -ErrorAction SilentlyContinue
    if ($w32) {
        if ($w32.Status -eq "Running") {
            Write-Host "Stopping w32time..."
            Stop-Service -Name w32time -Force
        }
        Set-Service -Name w32time -StartupType Disabled
        Write-Host "w32time is stopped and disabled."
    } else {
        Write-Warning "w32time service not found; nothing to disable."
    }
} else {
    $w32 = Get-Service -Name w32time -ErrorAction SilentlyContinue
    if ($w32 -and $w32.Status -eq "Running") {
        Write-Warning "w32time is running and will fight with GPS time sync."
        Write-Warning "Re-run with -DisableW32Time, or stop/disable w32time manually."
    }
}

Write-Host "Installing service '$ServiceName'..."
$appArgs = @("-u", $app)
if ($ServeNtp) {
    $appArgs += @("--serve-ntp", "--ntp-unsync-after", "$NtpUnsyncAfter")
}
$installArgs = @("install", $ServiceName, $python) + $appArgs
Invoke-Nssm $installArgs

Invoke-Nssm @("set", $ServiceName, "DisplayName", "GPS Time Sync")
$description = "Set the Windows clock from ESP32-C3 GPS 1PPS over USB CDC."
if ($ServeNtp) {
    $description += " Serve NTP on UDP 123 only while GPS sync is valid."
}
Invoke-Nssm @("set", $ServiceName, "Description", $description)
Invoke-Nssm @("set", $ServiceName, "AppDirectory", $appDir)
Invoke-Nssm @("set", $ServiceName, "Start", "SERVICE_AUTO_START")
Invoke-Nssm @("set", $ServiceName, "ObjectName", "LocalSystem")

# Keep Python tracebacks even though the app has its own rotating log.
Invoke-Nssm @("set", $ServiceName, "AppStdout", $stdoutLog)
Invoke-Nssm @("set", $ServiceName, "AppStderr", $stderrLog)
Invoke-Nssm @("set", $ServiceName, "AppRotateFiles", "1")
Invoke-Nssm @("set", $ServiceName, "AppRotateOnline", "1")
Invoke-Nssm @("set", $ServiceName, "AppRotateBytes", "5242880")

# Let Ctrl+C / graceful shutdown work, and restart on unexpected exit.
Invoke-Nssm @("set", $ServiceName, "AppStopMethodConsole", "10000")
Invoke-Nssm @("set", $ServiceName, "AppExit", "Default", "Restart")
Invoke-Nssm @("set", $ServiceName, "AppRestartDelay", "5000")
Invoke-Nssm @("set", $ServiceName, "AppEnvironmentExtra", "PYTHONUNBUFFERED=1", "PYTHONIOENCODING=utf-8")

if ($NoStart) {
    Write-Host "Service installed but not started (-NoStart)."
} else {
    Write-Host "Starting service '$ServiceName'..."
    Start-Service -Name $ServiceName
    Start-Sleep -Seconds 2
    Get-Service -Name $ServiceName | Format-Table -AutoSize
}

Write-Host ""
Write-Host "Application log: $env:ProgramData\GpsTimeSync\gps_timesync.log"
Write-Host "Service stdout : $stdoutLog"
Write-Host "Service stderr : $stderrLog"
Write-Host ""
Write-Host "Verify with:"
Write-Host "  Get-Service $ServiceName"
Write-Host "  Get-Content `"$env:ProgramData\GpsTimeSync\gps_timesync.log`" -Tail 30 -Wait"
Write-Host "  w32tm /stripchart /computer:ntp.aliyun.com /dataonly /samples:5   # rough sanity check only"
if ($ServeNtp) {
    Write-Host "  Get-NetFirewallRule -DisplayName 'NTP Block (unsynced)'"
    Write-Host "  w32tm /query /configuration"
}
