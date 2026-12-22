# 一键编译重复检测原生版（C++ + WebView2 + WIC + Media Foundation），产物输出到 Dedupe\bin
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$mingw = if ($env:DD_MINGW) { $env:DD_MINGW } else { 'C:\tools\w64devkit\w64devkit' }
$webview2 = if ($env:DD_WEBVIEW2) { $env:DD_WEBVIEW2 } else { 'E:\toolchains\webview2' }

$gpp = Join-Path $mingw 'bin\g++.exe'
$windres = Join-Path $mingw 'bin\windres.exe'
if (-not (Test-Path -LiteralPath $gpp)) {
  throw "找不到 g++：$gpp（可用环境变量 DD_MINGW 指定 MinGW 目录）"
}
if (-not (Test-Path -LiteralPath $windres)) {
  throw "找不到 windres：$windres"
}

$includeDir = Join-Path $webview2 'build\native\include'
if (-not (Test-Path -LiteralPath (Join-Path $includeDir 'WebView2.h'))) {
  throw "找不到 WebView2 SDK：$includeDir（可用环境变量 DD_WEBVIEW2 指定 nuget 解压目录）"
}

$nativeDir = Join-Path $root 'native'
$pageDir = Join-Path $root 'src'
$sharedSrc = Join-Path (Split-Path $root) 'src'
$outDir = Join-Path $root 'bin'
$objDir = Join-Path $outDir 'obj'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

Write-Host "[1/4] 准备图标"
$iconPath = Join-Path $nativeDir 'dedupe.ico'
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
  # 多尺寸 ICO：每个尺寸单独缩放后以 PNG 内嵌（Vista+ 全支持），
  # 这样 16/24/32 这些小图标用的是专门下采样过的位图，而不是让系统自己缩 256
  $iconSizes = @(16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
  $source = [System.Drawing.Image]::FromFile($pngPath)
  try {
    $entries = @()
    foreach ($size in $iconSizes) {
      $bitmap = New-Object System.Drawing.Bitmap $size, $size
      try {
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        try {
          $graphics.Clear([System.Drawing.Color]::Transparent)
          $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
          $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
          $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
          $graphics.DrawImage($source, (New-Object System.Drawing.Rectangle 0, 0, $size, $size))
        } finally { $graphics.Dispose() }

        $pngStream = New-Object System.IO.MemoryStream
        try {
          $bitmap.Save($pngStream, [System.Drawing.Imaging.ImageFormat]::Png)
          $entries += [pscustomobject]@{ Size = $size; Bytes = $pngStream.ToArray() }
        } finally { $pngStream.Dispose() }
      } finally { $bitmap.Dispose() }
    }
  } finally { $source.Dispose() }

  $icoStream = New-Object System.IO.MemoryStream
  $writer = New-Object System.IO.BinaryWriter $icoStream
  try {
    $writer.Write([UInt16]0)                       # reserved
    $writer.Write([UInt16]1)                       # type: icon
    $writer.Write([UInt16]$entries.Count)
    $offset = 6 + 16 * $entries.Count
    foreach ($entry in $entries) {
      $dim = if ($entry.Size -ge 256) { 0 } else { $entry.Size }
      $writer.Write([Byte]$dim)                    # width
      $writer.Write([Byte]$dim)                    # height
      $writer.Write([Byte]0)                       # palette
      $writer.Write([Byte]0)                       # reserved
      $writer.Write([UInt16]1)                     # color planes
      $writer.Write([UInt16]32)                    # bits per pixel
      $writer.Write([UInt32]$entry.Bytes.Length)
      $writer.Write([UInt32]$offset)
      $offset += $entry.Bytes.Length
    }
    foreach ($entry in $entries) { $writer.Write($entry.Bytes) }
    [System.IO.File]::WriteAllBytes($iconPath, $icoStream.ToArray())
  } finally {
    $writer.Dispose()
    $icoStream.Dispose()
  }
  Write-Host ("  已生成 {0} 个尺寸的 ICO：{1}" -f $entries.Count, ($iconSizes -join '/'))
}

Write-Host "[2/4] 编译资源（图标 + 清单）"
$resObject = Join-Path $objDir 'dedupe.res.o'
& $windres --codepage=65001 -I $nativeDir -O coff (Join-Path $nativeDir 'app.rc') $resObject
if ($LASTEXITCODE -ne 0) { throw "windres 编译资源失败" }

Write-Host "[3/4] 编译并链接 Dedupe.exe"
$sources = @(
  (Join-Path $nativeDir 'main.cpp'),
  (Join-Path $nativeDir 'config.cpp'),
  (Join-Path $nativeDir 'engine.cpp'),
  (Join-Path $nativeDir 'hash.cpp'),
  (Join-Path $nativeDir 'webview_host.cpp'),
  (Join-Path $sharedSrc 'util.cpp')
)
$defines = @(
  '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
  '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-D_CRT_SECURE_NO_WARNINGS'
)
$exePath = Join-Path $outDir 'Dedupe.exe'
$arguments = @(
  '-std=c++17', '-O2', '-s', '-mwindows', '-finput-charset=utf-8', '-fexec-charset=utf-8',
  '-Wall', '-Wextra', '-Wno-unknown-pragmas', '-Wno-unused-parameter', '-Wno-cast-function-type'
) + $defines + @(
  '-I', $nativeDir, '-I', $root, '-I', $sharedSrc, '-I', $includeDir
) + $sources + @(
  $resObject, '-o', $exePath,
  '-lole32', '-loleaut32', '-luuid', '-luser32', '-lgdi32', '-lshell32', '-lshlwapi',
  '-lcomctl32', '-ldwmapi', '-lwindowscodecs', '-lmfplat', '-lmfreadwrite', '-lmfuuid',
  '-lpropsys', '-ladvapi32', '-lbcrypt', '-static-libgcc', '-static-libstdc++'
)

& $gpp @arguments
if ($LASTEXITCODE -ne 0) { throw "g++ 编译失败" }

Write-Host "[4/4] 复制 WebView2Loader.dll"
$loader = Join-Path $webview2 'build\native\x64\WebView2Loader.dll'
if (Test-Path -LiteralPath $loader) {
  Copy-Item -LiteralPath $loader -Destination (Join-Path $outDir 'WebView2Loader.dll') -Force
} else {
  Write-Warning "未找到 WebView2Loader.dll：$loader"
}

Write-Host ("构建完成：" + $exePath)
