@echo off
rem QingYan MemClean launcher: native C++ build (bin\MemClean.exe)
setlocal
set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "EXE=%APP_DIR%\bin\MemClean.exe"
if /i "%~1"=="--dry-run" goto :dryrun
if not exist "%EXE%" goto :nobuild
start "" "%EXE%"
exit /b 0
:nobuild
echo MemClean.exe not found: "%EXE%"
echo Run build-memclean.cmd to compile it first.
pause
exit /b 1
:dryrun
echo [dry-run] EXE=%EXE%
if exist "%EXE%" echo [dry-run] MemClean.exe found
exit /b 0
