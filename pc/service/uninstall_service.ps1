#requires -Version 5.1
<#
Stop and remove the GpsTimeSync service.

This does not re-enable w32time. If you disabled it during install and want
Windows time back, run:
  Set-Service w32time -StartupType Automatic
  Start-Service w32time
#>
[CmdletBinding()]
param(
    [string]$ServiceName = "GpsTimeSync"
)

$ErrorActionPreference = "Stop"

function Test-Admin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-Admin)) {
    throw "Run this script from an elevated PowerShell (Run as Administrator)."
}

$nssm = Join-Path $PSScriptRoot "nssm\nssm.exe"
$service = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue

if (-not $service) {
    Write-Host "Service '$ServiceName' is not installed."
    exit 0
}

Write-Host "Stopping service '$ServiceName'..."
try { Stop-Service -Name $ServiceName -Force -ErrorAction SilentlyContinue } catch { }

if (Test-Path -LiteralPath $nssm) {
    & $nssm stop $ServiceName
    & $nssm remove $ServiceName confirm
} else {
    # Fallback if the bundle's nssm.exe is gone.
    & sc.exe stop $ServiceName | Out-Null
    & sc.exe delete $ServiceName | Out-Null
}

Start-Sleep -Seconds 1
if (Get-Service -Name $ServiceName -ErrorAction SilentlyContinue) {
    throw "Service '$ServiceName' still exists after removal."
}

Write-Host "Service '$ServiceName' removed."
Write-Host "Logs were kept on disk: $env:ProgramData\GpsTimeSync\ and $PSScriptRoot\logs\"
