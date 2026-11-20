@echo off
chcp 65001 >nul
setlocal

rem Resolve absolute paths
set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "PS1_SCRIPT=%APP_DIR%\launch.ps1"
set "LOG_FILE=%APP_DIR%\launch_debug.log"

rem Clear old log
if exist "%LOG_FILE%" del "%LOG_FILE%"

echo [1/3] Checking dependencies...
echo APP_DIR=%APP_DIR% > "%LOG_FILE%"

rem Resolve PowerShell
set "PS_EXE=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%PS_EXE%" (
  for %%P in (powershell.exe) do set "PS_EXE=%%~$PATH:P"
)
echo PS_EXE=%PS_EXE% >> "%LOG_FILE%"

if not exist "%PS_EXE%" (
  echo [ERROR] PowerShell not found
  echo Please install Windows PowerShell 5.1
  pause
  exit /b 1
)

rem Launch
echo [2/3] Starting launcher.ps1...
"%PS_EXE%" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%PS1_SCRIPT%" >> "%LOG_FILE%" 2>&1
set "EXIT_CODE=%ERRORLEVEL%"

echo EXIT_CODE=%EXIT_CODE% >> "%LOG_FILE%"

if "%EXIT_CODE%" neq "0" (
  echo [3/3] Failed. See log: %LOG_FILE%
  echo.
  type "%LOG_FILE%"
  echo.
  pause
  exit /b %EXIT_CODE%
)

echo [3/3] Launch request sent successfully.
exit /b 0
