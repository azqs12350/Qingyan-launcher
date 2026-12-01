@echo off
rem QingYan Monitor launcher
rem Starts the native overlay at bin\Monitor.exe. Build it first with build-monitor.cmd.
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal

set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "EXE=%APP_DIR%\bin\Monitor.exe"
set "LOG_DIR=%APP_DIR%\logs"

if /i "%~1"=="--dry-run" goto :dryrun

if not exist "%EXE%" goto :nobuild

rem Single instance is handled inside the exe (Local\QingYan.Monitor.Overlay mutex)
start "" "%EXE%"
exit /b 0

:nobuild
echo Monitor.exe not found: "%EXE%"
echo Run build-monitor.cmd to compile the native overlay first.
pause
exit /b 1

:dryrun
echo [dry-run] APP_DIR=%APP_DIR%
echo [dry-run] EXE=%EXE%
echo [dry-run] LOG_DIR=%LOG_DIR%
if exist "%EXE%" echo [dry-run] Monitor.exe found
if exist "%EXE%" goto :dryrun_end
echo [dry-run] Monitor.exe missing (run build-monitor.cmd)
:dryrun_end
exit /b 0
