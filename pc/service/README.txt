GpsTimeSync Windows bundle
==========================

Requires: Windows 10/11 x64, ESP32-C3 USB device (VID:PID 303A:1001).

1. Foreground test (run in an elevated PowerShell; this WILL change the clock)
   .\run_timesync.cmd --once --verbose
   echo exit=$LASTEXITCODE

2. Install as an auto-start service (elevated)
   .\install_service.ps1 -DisableW32Time
   # omit -DisableW32Time if you manage the Windows Time service yourself

   To also serve NTP on UDP 123:
   .\install_service.ps1 -ServeNtp
   .\install_service.ps1 -ServeNtp -NtpUnsyncAfter 60
   # -ServeNtp and -DisableW32Time are mutually exclusive.
   # The app configures w32time (NoSync) and the NTP firewall rules.

3. Check status and logs
   Get-Service GpsTimeSync
   Get-Content "$env:ProgramData\GpsTimeSync\gps_timesync.log" -Tail 30 -Wait
   Get-Content .\logs\service-stderr.log -Tail 30 -Wait

4. Uninstall
   .\uninstall_service.ps1

Paths:
  Application log : %ProgramData%\GpsTimeSync\gps_timesync.log
  Service stdout  : .\logs\service-stdout.log
  Service stderr  : .\logs\service-stderr.log

Notes:
  - Python 3.13+ is required. Older Python has ~15.6ms time.time() resolution
    on Windows, which would corrupt the Offset calculation.
  - Do not run the foreground command while the service is running.
  - The service retries the serial port with 1/5/10/30s backoff if the board
    is unplugged; it discovers the port by VID:PID, not by a fixed COM number.
  - --serve-ntp starts with UDP 123 blocked; it opens only after the first
    valid 0x00 round, and closes again after --ntp-unsync-after seconds
    without valid GPS sync. It also blocks on graceful service stop.
  - NTP rules: "NTP Allow" and "NTP Block (unsynced)". w32time is set to
    Type=NoSync so it serves the GPS-set local clock without external sync.
  - A one-shot / graceful exit re-blocks UDP 123. Use the service (or a
    continuous foreground run) for long-term NTP serving.
  - Uninstall does not remove the NTP firewall rules or restore w32time.
    Clean up manually if needed:
      Remove-NetFirewallRule -DisplayName 'NTP Allow'
      Remove-NetFirewallRule -DisplayName 'NTP Block (unsynced)'
