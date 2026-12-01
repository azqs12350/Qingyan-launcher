@echo off
setlocal
rem Build the native Lightning Download UI (E:\C++ glass style) with w64devkit.
if exist "C:\tools\w64devkit\w64devkit\bin\gcc.exe" set PATH=C:\tools\w64devkit\w64devkit\bin;%PATH%

cd /d "%~dp0"

windres -I . -i app.rc -o app_res.o
if errorlevel 1 (
  echo [RES FAILED]
  exit /b 1
)

if not exist "..\bin" mkdir "..\bin"

g++ -std=c++17 -O2 -mwindows -static -static-libgcc -static-libstdc++ -Wall -Wno-unused-variable -Wno-unused-but-set-variable -DUNICODE -D_UNICODE -I src src\main.cpp src\ui.cpp src\gfx.cpp src\backend.cpp app_res.o -o "..\bin\video.exe" -lgdi32 -luser32 -lshell32 -lshlwapi -lwinhttp -lcomdlg32 -lole32 -luuid -ladvapi32 -lcrypt32 -lbcrypt
if errorlevel 1 (
  echo [BUILD FAILED]
  exit /b 1
)
echo [BUILD OK] ..\bin\video.exe
