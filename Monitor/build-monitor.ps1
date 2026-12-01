# 一键编译监控器原生版（C++ + GDI+ + PDH），产物输出到 Monitor\bin
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$mingw = if ($env:MON_MINGW) { $env:MON_MINGW } else { 'C:\tools\w64devkit\w64devkit' }

$gpp = Join-Path $mingw 'bin\g++.exe'
$windres = Join-Path $mingw 'bin\windres.exe'
if (-not (Test-Path -LiteralPath $gpp)) {
  throw "找不到 g++：$gpp（可用环境变量 MON_MINGW 指定 MinGW 目录）"
}
if (-not (Test-Path -LiteralPath $windres)) {
  throw "找不到 windres：$windres"
}

$nativeDir = Join-Path $root 'native'
$outDir = Join-Path $root 'bin'
$objDir = Join-Path $outDir 'obj'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

Write-Host "[1/3] 准备图标"
$iconPath = Join-Path $nativeDir 'monitor.ico'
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
    $writer.Write([Byte]0)              # width 0 -> 256
    $writer.Write([Byte]0)              # height 0 -> 256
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

Write-Host "[2/3] 编译资源（图标 + 清单）"
$resObject = Join-Path $objDir 'monitor.res.o'
& $windres --codepage=65001 -I $nativeDir -O coff (Join-Path $nativeDir 'app.rc') $resObject
if ($LASTEXITCODE -ne 0) { throw "windres 编译资源失败" }

Write-Host "[3/3] 编译并链接 Monitor.exe"
$sources = @(
  (Join-Path $nativeDir 'main.cpp'),
  (Join-Path $nativeDir 'metrics.cpp')
)
$defines = @(
  '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
  '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-DNTDDI_VERSION=0x0A000000'
)
$exePath = Join-Path $outDir 'Monitor.exe'
$arguments = @(
  '-std=c++17', '-O2', '-s', '-mwindows', '-municode',
  '-finput-charset=utf-8', '-fexec-charset=utf-8',
  '-Wall', '-Wextra', '-Wno-unknown-pragmas', '-Wno-unused-parameter'
) + $defines + @(
  '-I', $nativeDir
) + $sources + @(
  $resObject, '-o', $exePath,
  '-lgdiplus', '-lgdi32', '-luser32', '-lshell32', '-lpdh', '-liphlpapi',
  '-ladvapi32', '-lole32', '-luuid'
)

& $gpp @arguments
if ($LASTEXITCODE -ne 0) { throw "g++ 编译失败" }

Write-Host ("构建完成：" + $exePath)
