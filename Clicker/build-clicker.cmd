@echo off
rem Build Clicker native (C++ + WebView2) into Clicker\bin
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-clicker.ps1"
if errorlevel 1 pause
