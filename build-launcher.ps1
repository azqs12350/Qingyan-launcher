# 一键构建清砚（C++ + WebView2），产物输出到 bin\QingYan.exe
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$mingw = if ($env:QINGYAN_MINGW) { $env:QINGYAN_MINGW } else { 'C:\tools\w64devkit\w64devkit' }
$webview2 = if ($env:QINGYAN_WEBVIEW2) { $env:QINGYAN_WEBVIEW2 } else { 'E:\toolchains\webview2' }

$gpp = Join-Path $mingw 'bin\g++.exe'
$windres = Join-Path $mingw 'bin\windres.exe'
if (-not (Test-Path -LiteralPath $gpp)) {
  throw "找不到 g++：$gpp（可用环境变量 QINGYAN_MINGW 指定 MinGW 目录）"
}
if (-not (Test-Path -LiteralPath $windres)) {
  throw "找不到 windres：$windres"
}

$includeDir = Join-Path $webview2 'build\native\include'
$webviewHeader = Join-Path $includeDir 'WebView2.h'
if (-not (Test-Path -LiteralPath $webviewHeader)) {
  throw "找不到 WebView2 SDK：$webviewHeader（可用环境变量 QINGYAN_WEBVIEW2 指定 nuget 解压目录）"
}

$outDir = Join-Path $root 'bin'
$objDir = Join-Path $outDir 'obj'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

$sourceRoot = Join-Path $root 'src'
$sources = @('main.cpp', 'launcher.cpp', 'util.cpp', 'webview_host.cpp') | ForEach-Object { Join-Path $sourceRoot $_ }

$defines = @(
  '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
  '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00'
)

Write-Host "[1/3] 编译资源（图标 + 清单）"
$resObject = Join-Path $objDir 'app.res.o'
& $windres --codepage=65001 -I $sourceRoot -O coff (Join-Path $sourceRoot 'app.rc') $resObject
if ($LASTEXITCODE -ne 0) { throw "windres 编译资源失败" }

Write-Host "[2/3] 编译并链接 QingYan.exe"
$exePath = Join-Path $outDir 'QingYan.exe'
$arguments = @(
  '-std=c++17', '-O2', '-s', '-mwindows', '-finput-charset=utf-8', '-fexec-charset=utf-8',
  '-Wall', '-Wextra', '-Wno-unknown-pragmas'
) + $defines + @(
  '-I', $sourceRoot, '-I', $includeDir
) + $sources + @(
  $resObject, '-o', $exePath,
  '-lole32', '-loleaut32', '-luuid', '-luser32', '-lgdi32',
  '-lshell32', '-lshlwapi', '-lcomctl32', '-ldwmapi'
)

& $gpp @arguments
if ($LASTEXITCODE -ne 0) { throw "g++ 编译失败" }

Write-Host "[3/3] 复制 WebView2Loader.dll"
$loader = Join-Path $webview2 'build\native\x64\WebView2Loader.dll'
if (Test-Path -LiteralPath $loader) {
  Copy-Item -LiteralPath $loader -Destination (Join-Path $outDir 'WebView2Loader.dll') -Force
} else {
  Write-Warning "未找到 WebView2Loader.dll：$loader"
}

Write-Host ("构建完成：" + $exePath)
