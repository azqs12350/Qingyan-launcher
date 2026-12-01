@echo off
rem QingYan video downloader: native C++ build (bin\video.exe)
setlocal
set "APP_DIR=%~dp0"
if "%APP_DIR:~-1%"=="\" set "APP_DIR=%APP_DIR:~0,-1%"
set "EXE=%APP_DIR%\bin\video.exe"
if not exist "%EXE%" goto :nobuild
start "" "%EXE%"
exit /b 0
:nobuild
echo video.exe not found: "%EXE%"
echo Run native\build.bat to compile it first.
pause
exit /b 1
