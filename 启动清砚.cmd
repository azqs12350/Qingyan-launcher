@echo off
rem QingYan launcher bootstrap
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal

set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"

set "ELECTRON_EXE=%APP_DIR%\node_modules\electron\dist\electron.exe"

if /i "%~1"=="--dry-run" goto :dryrun

pushd "%APP_DIR%" 2>nul
if errorlevel 1 goto :nodir

if exist "%ELECTRON_EXE%" goto :start

echo [1/2] Installing dependencies with npmmirror ...
call npm install --registry=https://registry.npmmirror.com
if errorlevel 1 goto :npmfail

if not exist "%ELECTRON_EXE%" goto :noelectron
goto :start

:start
echo [2/2] Starting QingYan launcher ...
start "" "%ELECTRON_EXE%" "%APP_DIR%"
popd
exit /b 0

:nodir
echo Cannot enter directory: "%APP_DIR%"
pause
exit /b 1

:npmfail
echo Dependency installation failed.
popd
pause
exit /b 1

:noelectron
echo Electron binary still missing: "%ELECTRON_EXE%"
popd
pause
exit /b 1

:dryrun
echo [dry-run] APP_DIR=%APP_DIR%
echo [dry-run] ELECTRON_EXE=%ELECTRON_EXE%
if exist "%ELECTRON_EXE%" echo [dry-run] electron binary found
if exist "%ELECTRON_EXE%" goto :dryrun_end
echo [dry-run] electron binary missing, npm install would run
:dryrun_end
exit /b 0
