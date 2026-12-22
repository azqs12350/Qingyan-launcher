@echo off
rem Build StarPage native (C++ + WebView2) into StarPage\bin
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-starpage.ps1"
if errorlevel 1 (
  echo.
  echo Build failed.
  if "%~1"=="" pause
  exit /b 1
)
