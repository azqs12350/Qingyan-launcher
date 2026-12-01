@echo off
rem QingYan Optimize launcher: native C++ build (bin\Optimize.exe)
setlocal
set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "EXE=%APP_DIR%\bin\Optimize.exe"
if /i "%~1"=="--dry-run" goto :dryrun
if not exist "%EXE%" goto :nobuild
start "" "%EXE%"
exit /b 0
:nobuild
echo Optimize.exe not found: "%EXE%"
echo Run build-optimize.cmd to compile it first.
pause
exit /b 1
:dryrun
echo [dry-run] EXE=%EXE%
if exist "%EXE%" echo [dry-run] Optimize.exe found
exit /b 0
