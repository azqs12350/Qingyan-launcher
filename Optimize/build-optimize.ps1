# 编译清砚「系统优化」原生版（纯 C++ / Win32 玻璃拟态界面），产物输出到 Optimize\bin
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$mingw = if ($env:OPT_MINGW) { $env:OPT_MINGW } else { 'C:\tools\w64devkit\w64devkit' }

$gpp = Join-Path $mingw 'bin\g++.exe'
$windres = Join-Path $mingw 'bin\windres.exe'
if (-not (Test-Path -LiteralPath $gpp)) {
  throw "找不到 g++：$gpp（可用环境变量 OPT_MINGW 指定 MinGW 目录）"
}
if (-not (Test-Path -LiteralPath $windres)) {
  throw "找不到 windres：$windres"
}

$nativeDir = Join-Path $root 'native'
$outDir = Join-Path $root 'bin'
$objDir = Join-Path $outDir 'obj'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

Write-Host '[1/4] 准备图标'
$iconPath = Join-Path $nativeDir 'optimize.ico'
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
    $writer.Write([UInt16]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]1)
    $writer.Write([Byte]0)
    $writer.Write([Byte]0)
    $writer.Write([Byte]0)
    $writer.Write([Byte]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]32)
    $writer.Write([UInt32]$pngBytes.Length)
    $writer.Write([UInt32]22)
    $writer.Write($pngBytes)
    [System.IO.File]::WriteAllBytes($iconPath, $ico.ToArray())
  } finally {
    $writer.Dispose()
    $ico.Dispose()
  }
}

Write-Host '[2/4] 编译资源（图标 + 清单）'
$resObject = Join-Path $objDir 'optimize.res.o'
& $windres --codepage=65001 -I $nativeDir -O coff (Join-Path $nativeDir 'app.rc') $resObject
if ($LASTEXITCODE -ne 0) { throw 'windres 编译资源失败' }

Write-Host '[3/4] 编译并链接 Optimize.exe'
$sources = @(
  (Join-Path $nativeDir 'main.cpp'),
  (Join-Path $nativeDir 'engine.cpp')
)
$defines = @(
  '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
  '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00'
)
$exePath = Join-Path $outDir 'Optimize.exe'
$arguments = @(
  '-std=c++17', '-O2', '-s', '-mwindows', '-finput-charset=utf-8', '-fexec-charset=utf-8',
  '-Wall', '-Wextra', '-Wno-unknown-pragmas', '-Wno-unused-parameter', '-Wno-unused-function',
  '-static', '-static-libgcc', '-static-libstdc++'
) + $defines + @(
  '-I', $nativeDir
) + $sources + @(
  $resObject, '-o', $exePath,
  '-luser32', '-lgdi32', '-ladvapi32', '-lshell32', '-ldwmapi', '-lole32'
)

& $gpp @arguments
if ($LASTEXITCODE -ne 0) { throw 'g++ 编译失败' }

Write-Host '[4/4] 完成'
Write-Host ("构建完成：" + $exePath)
