@echo off
rem QingYan Monitor launcher
rem Restarts the desktop performance overlay. All paths are resolved from this folder.
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal

set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "SCRIPT=%APP_DIR%\Monitor.ps1"
set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"

if /i "%~1"=="--dry-run" goto :dryrun

if not exist "%SCRIPT%" goto :noscript
if not exist "%PS%" goto :nops

rem Stop the previous instance (only the PowerShell process running Monitor.ps1), then wait for exit
"%PS%" -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command "$n='Moni'+'tor.ps1'; $alive=@(Get-CimInstance Win32_Process -Filter \"Name='powershell.exe'\" | Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -and $_.CommandLine.IndexOf($n,[StringComparison]::OrdinalIgnoreCase) -ge 0 }); foreach($x in $alive){ Stop-Process -Id $x.ProcessId -Force -ErrorAction SilentlyContinue }; $deadline=(Get-Date).AddSeconds(10); do { Start-Sleep -Milliseconds 200; $left=@(Get-CimInstance Win32_Process -Filter \"Name='powershell.exe'\" | Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -and $_.CommandLine.IndexOf($n,[StringComparison]::OrdinalIgnoreCase) -ge 0 }) } while ($left.Count -gt 0 -and (Get-Date) -lt $deadline); if ($left.Count -gt 0) { exit 1 } else { exit 0 }"
if errorlevel 1 goto :stillrunning

start "" "%PS%" -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -STA -File "%SCRIPT%"
exit /b 0

:stillrunning
echo Previous monitor instance did not exit; start cancelled.
pause
exit /b 1

:noscript
echo Monitor.ps1 not found next to this launcher: "%SCRIPT%"
pause
exit /b 1

:nops
echo Windows PowerShell not found: "%PS%"
pause
exit /b 1

:dryrun
echo [dry-run] APP_DIR=%APP_DIR%
echo [dry-run] SCRIPT=%SCRIPT%
echo [dry-run] POWERSHELL=%PS%
echo [dry-run] LOG_DIR=%APP_DIR%\logs
if exist "%SCRIPT%" echo [dry-run] Monitor.ps1 found
if exist "%SCRIPT%" goto :dryrun_end
echo [dry-run] Monitor.ps1 missing
:dryrun_end
exit /b 0
