@echo off
rem QingYan Cleaner launcher: native C++ build (bin\Cleaner.exe)
rem Arguments: --dry-run  print resolved paths only, do not start anything
setlocal
set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "EXE=%APP_DIR%\bin\Cleaner.exe"
if /i "%~1"=="--dry-run" goto :dryrun
if not exist "%EXE%" goto :nobuild
start "" "%EXE%"
exit /b 0
:nobuild
echo Cleaner.exe not found: "%EXE%"
echo Run native\build.bat to compile the native build first.
pause
exit /b 1
:dryrun
echo [dry-run] APP_DIR=%APP_DIR%
echo [dry-run] EXE=%EXE%
if exist "%EXE%" echo [dry-run] Cleaner.exe found
if exist "%EXE%" goto :end
echo [dry-run] Cleaner.exe missing (run native\build.bat)
:end
exit /b 0
