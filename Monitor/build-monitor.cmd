@echo off
rem Build the native monitor overlay (C++). Output: Monitor\bin\Monitor.exe
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-monitor.ps1"
exit /b %errorlevel%
