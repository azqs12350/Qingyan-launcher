@echo off
rem QingYan Dedupe launcher
rem Uses the shared Python runtime at ..\runtime and runs with this folder as cwd
rem Arguments: --dry-run  print resolved paths only, do not start anything
rem User-facing messages live in launch.ps1 (UTF-8 with BOM), never here.
setlocal
chcp 936 >nul

set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
set "DRY="
if /i "%~1"=="--dry-run" set "DRY=-DryRun"

"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch.ps1" %DRY%
set "CODE=%ERRORLEVEL%"

endlocal & exit /b %CODE%
