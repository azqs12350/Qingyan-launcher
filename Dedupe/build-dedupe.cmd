@echo off
rem Build Dedupe native edition (C++ + WebView2). Logic lives in build-dedupe.ps1.
rem ASCII only: user-facing messages are printed by the ps1 script.
setlocal
set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-dedupe.ps1" %*
set "CODE=%ERRORLEVEL%"
endlocal & exit /b %CODE%
