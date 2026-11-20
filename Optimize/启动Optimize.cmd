@echo off
rem QingYan Optimize launcher
rem User-facing messages live in launch.ps1 (UTF-8 with BOM), never here.
setlocal
chcp 936 >nul

set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"

"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch.ps1"
set "CODE=%ERRORLEVEL%"

endlocal & exit /b %CODE%
