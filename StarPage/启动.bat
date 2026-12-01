@echo off
rem StarPage launcher: starts the native C++ build (bin\StarPage.exe).
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal

cd /d "%~dp0"

if /i "%~1"=="--dry-run" goto :dryrun

if not exist "bin\StarPage.exe" goto :missing

start "" "bin\StarPage.exe"
exit /b 0

:missing
echo [ERROR] bin\StarPage.exe not found.
echo         Build it first with build-starpage.cmd
pause
exit /b 1

:dryrun
echo [dry-run] APP_DIR=%CD%
echo [dry-run] NATIVE=bin\StarPage.exe
if exist "bin\StarPage.exe" echo [dry-run] native found
if not exist "bin\StarPage.exe" echo [dry-run] native missing, run build-starpage.cmd
exit /b 0