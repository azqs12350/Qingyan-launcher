@echo off
rem Clicker launcher: starts the native C++ build (bin\Clicker.exe).
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal

cd /d "%~dp0"

if /i "%~1"=="--dry-run" goto :dryrun

if not exist "bin\Clicker.exe" goto :missing

start "" "bin\Clicker.exe"
exit /b 0

:missing
echo [ERROR] bin\Clicker.exe not found.
echo         Build it first with build-clicker.cmd
pause
exit /b 1

:dryrun
echo [dry-run] APP_DIR=%CD%
echo [dry-run] NATIVE=bin\Clicker.exe
if exist "bin\Clicker.exe" echo [dry-run] native found
if not exist "bin\Clicker.exe" echo [dry-run] native missing, run build-clicker.cmd
exit /b 0
