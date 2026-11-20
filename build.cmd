@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

REM ================== settings ==================
REM Build target: dir = plain folder (fast, no self-extract, no installer)
REM Keep "dir" for folder output; change to "portable" or "nsis" if needed later.
set "TARGET=dir"
REM ==============================================

echo ================================================
echo  QingYan Launcher - Portable Build
echo ================================================
echo.

REM ---------- 1. locate Node ----------
set "NODE_BIN="
for /d %%D in (".node\*") do if exist "%%~fD\node.exe" set "NODE_BIN=%%~fD\node.exe"
if not defined NODE_BIN for %%N in (node.exe) do if exist "%%~$PATH:N" set "NODE_BIN=%%~$PATH:N"
if not defined NODE_BIN goto :no_node
echo [OK] Node         %NODE_BIN%
for /f "tokens=*" %%v in ('"%NODE_BIN%" -v') do echo [OK] Node version %%v

REM ---------- 2. electron local zip ----------
set "E_ZIP="
for %%Z in (".electron-cache\electron-v*-win32-x64.zip") do set "E_ZIP=%%~fZ"
if defined E_ZIP goto :have_zip

echo [INFO] Local electron zip not found, packing from node_modules\electron\dist ...
set "E_VER="
if exist "node_modules\electron\dist\version" for /f "tokens=*" %%v in ('type "node_modules\electron\dist\version"') do set "E_VER=%%v"
if not defined E_VER goto :no_ever
echo [INFO] Electron ver %E_VER%
if not exist ".electron-cache" mkdir ".electron-cache"
set "E_ZIP=%CD%\.electron-cache\electron-v%E_VER%-win32-x64.zip"
if not exist "node_modules\7zip-bin\win\x64\7za.exe" goto :no_7z
set "SEVENZIP=%CD%\node_modules\7zip-bin\win\x64\7za.exe"
pushd "node_modules\electron\dist"
"%SEVENZIP%" a -tzip "%E_ZIP%" * -x!debug.log -mx=1 -mmt=on >nul
popd
if not exist "%E_ZIP%" goto :pack_fail
echo [OK] Packed       %E_ZIP%

:have_zip
if not defined E_ZIP set "E_ZIP=%CD%\.electron-cache\electron-v33.4.11-win32-x64.zip"
echo [OK] Electron zip %E_ZIP%

REM ---------- 3. icon (must be >= 256x256) ----------
set "ICON=build\icon.ico"
if exist "build\icon.ico" goto :icon_ok
set "ICON=build\icon.png"
if exist "build\icon.png" goto :icon_ok
goto :no_icon

:icon_ok
echo [OK] Icon         %ICON%

REM ---------- 4. clean ----------
echo.
echo [INFO] Cleaning old dist ...
if exist "dist" rmdir /s /q "dist"

REM ---------- 5. build ----------
echo.
echo [INFO] Building folder output  (about 1-3 min) ...
echo.
"%NODE_BIN%" "node_modules\electron-builder\cli.js" --win %TARGET% --config.electronDist="%CD%\.electron-cache" --config.win.icon="%CD%\%ICON%"
if errorlevel 1 goto :build_fail

REM ---------- 6. result ----------
echo.
echo ================================================
echo  Build complete
echo ================================================
echo Output folder: %CD%\dist
set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%PS%" set "PS=powershell.exe"
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "tools\finalize-output.ps1"
echo.
pause
exit /b 0

:no_node
echo [ERROR] Node.js not found.
echo         Put a portable Node at: .node\node-vXX-win-x64\node.exe
echo         Download: https://npmmirror.com/mirrors/node/
echo.
pause
exit /b 1

:no_ever
echo [ERROR] Cannot detect electron version (node_modules\electron\dist\version missing).
echo         Run "npm install" first.
echo.
pause
exit /b 1

:no_7z
echo [ERROR] 7za.exe not found: node_modules\7zip-bin\win\x64\7za.exe
echo.
pause
exit /b 1

:pack_fail
echo [ERROR] Failed to pack electron zip.
echo.
pause
exit /b 1

:no_icon
echo [ERROR] No icon found in build\  (icon.ico or icon.png)
echo.
pause
exit /b 1

:build_fail
echo.
echo [ERROR] Build failed.
echo.
pause
exit /b 1
