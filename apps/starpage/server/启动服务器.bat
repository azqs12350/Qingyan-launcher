@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "NODE_EXE="

rem 1) Use system Node.js if it is version 18 or newer
where node >nul 2>nul
if errorlevel 1 goto try_portable
for /f "delims=v." %%a in ('node -v') do set "NODE_MAJOR=%%a"
if "!NODE_MAJOR!"=="" goto try_portable
if !NODE_MAJOR! LSS 18 goto try_portable
set "NODE_EXE=node"
goto run

:try_portable
rem 2) Use the portable copy downloaded by a previous run
if exist "node\node.exe" (
  set "NODE_EXE=node\node.exe"
  goto run
)

rem 3) Download portable Node.js automatically (no admin required)
echo [INFO] Node.js 18+ not found. Installing portable Node.js ...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install-node.ps1"
if exist "node\node.exe" (
  set "NODE_EXE=node\node.exe"
  goto run
)

echo.
echo [ERROR] Automatic installation failed. Install Node.js 18+ manually:
echo         https://nodejs.org/en/download
echo.
pause
exit /b 1

:run
echo ==========================================
echo  StarPage server - port 8787
echo  Keep this window open while using the app.
echo  Close it to stop the server.
echo ==========================================
echo.
"!NODE_EXE!" server.js 8787
echo.
echo [ERROR] Server stopped. Check the messages above.
pause