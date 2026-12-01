@echo off
rem Build QingYan Optimize native (pure C++ / Win32 glass UI) into Optimize\bin
rem All Chinese messages live in build-optimize.ps1 (UTF-8 with BOM), never here.
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-optimize.ps1"
if errorlevel 1 pause
