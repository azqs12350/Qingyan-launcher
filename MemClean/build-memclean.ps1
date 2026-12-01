# 一键编译内存清理原生版（C++ + WebView2），产物输出到 MemClean\bin
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$mingw = if ($env:MC_MINGW) { $env:MC_MINGW } else { 'C:\tools\w64devkit\w64devkit' }
$webview2 = if ($env:MC_WEBVIEW2) { $env:MC_WEBVIEW2 } else { 'E:\toolchains\webview2' }

$gpp = Join-Path $mingw 'bin\g++.exe'
$windres = Join-Path $mingw 'bin\windres.exe'
if (-not (Test-Path -LiteralPath $gpp)) {
  throw "找不到 g++：$gpp（可用环境变量 MC_MINGW 指定 MinGW 目录）"
}
if (-not (Test-Path -LiteralPath $windres)) {
  throw "找不到 windres：$windres"
}

$includeDir = Join-Path $webview2 'build\native\include'
if (-not (Test-Path -LiteralPath (Join-Path $includeDir 'WebView2.h'))) {
  throw "找不到 WebView2 SDK：$includeDir（可用环境变量 MC_WEBVIEW2 指定 nuget 解压目录）"
}

$nativeDir = Join-Path $root 'native'
$sharedSrc = Join-Path (Split-Path $root) 'src'
$outDir = Join-Path $root 'bin'
$objDir = Join-Path $outDir 'obj'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

# 上次启动的实例会锁住 bin\MemClean.exe 与 WebView2Loader.dll，先关掉再编译
$running = Get-Process -Name MemClean -ErrorAction SilentlyContinue
if ($running) {
  Write-Host '[0/4] 关闭正在运行的 MemClean'
  $running | Stop-Process -Force -ErrorAction SilentlyContinue
  Start-Sleep -Milliseconds 800
}

Write-Host '[1/4] 准备图标'
$iconPath = Join-Path $nativeDir 'memclean.ico'
$pngPath = Join-Path $root 'build\icon.png'
$needIcon = $true
if (Test-Path -LiteralPath $iconPath) {
  $needIcon = (Test-Path -LiteralPath $pngPath) -and
              ((Get-Item -LiteralPath $pngPath).LastWriteTime -gt (Get-Item -LiteralPath $iconPath).LastWriteTime)
}
if ($needIcon) {
  if (-not (Test-Path -LiteralPath $pngPath)) {
    throw "缺少图标源文件：$pngPath"
  }
  Add-Type -AssemblyName System.Drawing
  # ICO 容器内嵌 256x256 PNG：Windows Vista+ 支持，windres 也能原样写入资源
  $bitmap = New-Object System.Drawing.Bitmap 256, 256
  try {
    $source = [System.Drawing.Image]::FromFile($pngPath)
    try {
      $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
      try {
        $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $graphics.Clear([System.Drawing.Color]::Transparent)
        $graphics.DrawImage($source, 0, 0, 256, 256)
      } finally { $graphics.Dispose() }
    } finally { $source.Dispose() }

    $pngStream = New-Object System.IO.MemoryStream
    try {
      $bitmap.Save($pngStream, [System.Drawing.Imaging.ImageFormat]::Png)
      $pngBytes = $pngStream.ToArray()
    } finally { $pngStream.Dispose() }
  } finally { $bitmap.Dispose() }

  $ico = New-Object System.IO.MemoryStream
  $writer = New-Object System.IO.BinaryWriter $ico
  try {
    $writer.Write([UInt16]0)            # reserved
    $writer.Write([UInt16]1)            # type = icon
    $writer.Write([UInt16]1)            # count
    $writer.Write([Byte]0)              # width 0 → 256
    $writer.Write([Byte]0)              # height 0 → 256
    $writer.Write([Byte]0)              # palette
    $writer.Write([Byte]0)              # reserved
    $writer.Write([UInt16]1)            # planes
    $writer.Write([UInt16]32)           # bit count
    $writer.Write([UInt32]$pngBytes.Length)
    $writer.Write([UInt32]22)           # image offset
    $writer.Write($pngBytes)
    [System.IO.File]::WriteAllBytes($iconPath, $ico.ToArray())
  } finally {
    $writer.Dispose()
    $ico.Dispose()
  }
}

Write-Host '[2/4] 编译资源（图标 + 清单）'
$resObject = Join-Path $objDir 'memclean.res.o'
& $windres --codepage=65001 -I $nativeDir -O coff (Join-Path $nativeDir 'app.rc') $resObject
if ($LASTEXITCODE -ne 0) { throw 'windres 编译资源失败' }

Write-Host '[3/4] 编译并链接 MemClean.exe'
$sources = @(
  (Join-Path $nativeDir 'main.cpp'),
  (Join-Path $nativeDir 'engine.cpp'),
  (Join-Path $nativeDir 'store.cpp'),
  (Join-Path $nativeDir 'webview_host.cpp'),
  (Join-Path $sharedSrc 'util.cpp')
)
$defines = @(
  '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
  '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00'
)
$exePath = Join-Path $outDir 'MemClean.exe'
$arguments = @(
  '-std=c++17', '-O2', '-s', '-mwindows', '-finput-charset=utf-8', '-fexec-charset=utf-8',
  '-Wall', '-Wextra', '-Wno-unknown-pragmas', '-Wno-unused-parameter'
) + $defines + @(
  '-I', $nativeDir, '-I', $root, '-I', $sharedSrc, '-I', $includeDir
) + $sources + @(
  $resObject, '-o', $exePath,
  '-lole32', '-loleaut32', '-luuid', '-luser32', '-lgdi32',
  '-lshell32', '-lshlwapi', '-lcomctl32', '-ldwmapi', '-ladvapi32'
)

& $gpp @arguments
if ($LASTEXITCODE -ne 0) { throw 'g++ 编译失败' }

Write-Host '[4/4] 复制 WebView2Loader.dll'
$loader = Join-Path $webview2 'build\native\x64\WebView2Loader.dll'
if (Test-Path -LiteralPath $loader) {
  Copy-Item -LiteralPath $loader -Destination (Join-Path $outDir 'WebView2Loader.dll') -Force
} else {
  Write-Warning "未找到 WebView2Loader.dll：$loader"
}

Write-Host ("构建完成：" + $exePath)
