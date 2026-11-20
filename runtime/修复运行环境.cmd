@echo off
rem QingYan shared Python runtime repair
rem Reinstalls every dependency listed in requirements.lock
rem Arguments: --dry-run  print resolved paths only, do not run anything
rem User-facing messages live in launch-runtime.ps1 (UTF-8 with BOM), never here.
setlocal
chcp 936 >nul

set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"

"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch-runtime.ps1" -Repair -Force %*
set "CODE=%ERRORLEVEL%"

endlocal & exit /b %CODE%
