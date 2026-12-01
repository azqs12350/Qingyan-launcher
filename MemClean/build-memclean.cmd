@echo off
rem Build MemClean native (C++ + WebView2) into MemClean\bin
rem All Chinese messages live in build-memclean.ps1 (UTF-8 with BOM), never here.
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-memclean.ps1"
if errorlevel 1 pause
