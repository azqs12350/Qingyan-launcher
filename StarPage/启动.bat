@echo off
rem StarPage launcher
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal

cd /d "%~dp0"

if /i "%~1"=="--dry-run" goto :dryrun

if not exist "node_modules\electron\dist\electron.exe" goto :noelectron

start "" "node_modules\electron\dist\electron.exe" .
exit /b 0

:noelectron
echo [ERROR] Electron not found. Please run "npm install" in this folder first.
pause
exit /b 1

:dryrun
echo [dry-run] APP_DIR=%CD%
echo [dry-run] ELECTRON=node_modules\electron\dist\electron.exe
if exist "node_modules\electron\dist\electron.exe" echo [dry-run] electron found
if exist "node_modules\electron\dist\electron.exe" goto :dryrun_end
echo [dry-run] electron missing, run npm install first
:dryrun_end
exit /b 0
