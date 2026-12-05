@echo off
rem Run GpsTimeSync in the foreground. -u keeps logs unbuffered.
setlocal
set "HERE=%~dp0"
set "PYTHONUNBUFFERED=1"
set "PYTHONIOENCODING=utf-8"

if not exist "%HERE%python\python.exe" (
    echo [ERROR] python\python.exe not found. Copy the full bundle first.
    exit /b 2
)
if not exist "%HERE%app\gps_timesync.py" (
    echo [ERROR] app\gps_timesync.py not found. Copy the full bundle first.
    exit /b 2
)

"%HERE%python\python.exe" -u "%HERE%app\gps_timesync.py" %*
exit /b %ERRORLEVEL%
