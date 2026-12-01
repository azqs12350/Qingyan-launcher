@echo off
rem QingYan launcher bootstrap: delegate to start-qingyan.ps1 (same folder)
rem Arguments: --build  compile first; --dry-run  print resolved paths only
setlocal

set "PS1=%~dp0start-qingyan.ps1"
if not exist "%PS1%" goto :missing

set "PSEXE=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%PSEXE%" set "PSEXE=powershell.exe"

set "ARGS="
if /i "%~1"=="--build" set "ARGS=-Build"
if /i "%~1"=="--dry-run" set "ARGS=-DryRun"

"%PSEXE%" -NoProfile -ExecutionPolicy Bypass -File "%PS1%" %ARGS%
exit /b %errorlevel%

:missing
echo Start script not found: "%PS1%"
pause
exit /b 1
