@echo off
setlocal
set GCC=C:\tools\w64devkit\w64devkit\bin\g++.exe
set RC=C:\tools\w64devkit\w64devkit\bin\windres.exe
cd /d "%~dp0"

"%RC%" -I. -O coff -o app.res app.rc
if errorlevel 1 goto err

"%GCC%" -std=c++17 -O2 -municode -mwindows -finput-charset=UTF-8 -fexec-charset=UTF-8 ^
  main.cpp raster.cpp theme.cpp controls.cpp pages.cpp shell.cpp backend.cpp app.res ^
  -o Cleaner.exe ^
  -lgdi32 -luser32 -lshell32 -lole32 -loleaut32 -luuid -ldwmapi -lshlwapi -lcomctl32 -ladvapi32
if errorlevel 1 goto err

echo Build OK: Cleaner.exe
exit /b 0

:err
echo Build FAILED
exit /b 1
