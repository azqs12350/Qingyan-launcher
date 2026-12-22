# 一键编译星页原生版（C++ + WebView2），产物输出到 StarPage\bin
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$mingw = if ($env:SP_MINGW) { $env:SP_MINGW } else { 'C:\tools\w64devkit\w64devkit' }
$webview2 = if ($env:SP_WEBVIEW2) { $env:SP_WEBVIEW2 } else { 'E:\toolchains\webview2' }

$gpp = Join-Path $mingw 'bin\g++.exe'
$windres = Join-Path $mingw 'bin\windres.exe'
if (-not (Test-Path -LiteralPath $gpp)) {
  throw "找不到 g++：$gpp（可用环境变量 SP_MINGW 指定 MinGW 目录）"
}
if (-not (Test-Path -LiteralPath $windres)) {
  throw "找不到 windres：$windres"
}

$includeDir = Join-Path $webview2 'build\native\include'
if (-not (Test-Path -LiteralPath (Join-Path $includeDir 'WebView2.h'))) {
  throw "找不到 WebView2 SDK：$includeDir（可用环境变量 SP_WEBVIEW2 指定 nuget 解压目录）"
}

$nativeDir = Join-Path $root 'native'
$pageDir = Join-Path $root 'src'
$sharedSrc = Join-Path (Split-Path $root) 'src'
$outDir = Join-Path $root 'bin'
$objDir = Join-Path $outDir 'obj'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

Write-Host "[1/4] 准备图标"
$iconPath = Join-Path $nativeDir 'starpage.ico'
$pngPath = Join-Path $root 'build\icon.png'
$iconSetDir = Join-Path $root 'assets\icons'
# 优先用成套图标（assets\icons\{16,24,32,48,64,128,256}.png）：每个尺寸都由原图单独渲染，
# 小尺寸比「一张 256 让系统缩放」清楚得多。装配成多尺寸 ICO，windres 原样写进资源。
$sizes = @(16, 24, 32, 48, 64, 128, 256)
$setFiles = @()
foreach ($size in $sizes) { $setFiles += (Join-Path $iconSetDir "$size.png") }
$hasIconSet = $true
foreach ($file in $setFiles) { if (-not (Test-Path -LiteralPath $file)) { $hasIconSet = $false } }

$needIcon = $true
if ($hasIconSet) {
  if (Test-Path -LiteralPath $iconPath) {
    $iconTime = (Get-Item -LiteralPath $iconPath).LastWriteTime
    $needIcon = $false
    foreach ($file in $setFiles) {
      if ((Get-Item -LiteralPath $file).LastWriteTime -gt $iconTime) { $needIcon = $true }
    }
  }
} elseif (Test-Path -LiteralPath $iconPath) {
  $needIcon = (Test-Path -LiteralPath $pngPath) -and
              ((Get-Item -LiteralPath $pngPath).LastWriteTime -gt (Get-Item -LiteralPath $iconPath).LastWriteTime)
}

if ($needIcon -and $hasIconSet) {
  Add-Type -AssemblyName System.Drawing
  Add-Type -AssemblyName System.Runtime.InteropServices

  # 小尺寸写成 32 位 DIB（BITMAPINFOHEADER + BGRA + AND 掩码），256 才用 PNG。
  # 只放 PNG 条目时 Explorer 能显示，但部分老接口（LoadImage / 某些托盘路径）读不了。
  function New-DibEntry([string]$file, [int]$size) {
    $bitmap = [System.Drawing.Bitmap]::FromFile($file)
    try {
      $rect = New-Object System.Drawing.Rectangle 0, 0, $size, $size
      $data = $bitmap.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
                               [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
      try {
        $stride = $data.Stride
        $pixels = New-Object byte[] ($stride * $size)
        [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $pixels, 0, $pixels.Length)
      } finally { $bitmap.UnlockBits($data) }
    } finally { $bitmap.Dispose() }

    $maskStride = [math]::Floor(($size + 31) / 32) * 4
    $maskBytes = New-Object byte[] ($maskStride * $size)

    $stream = New-Object System.IO.MemoryStream
    $writer = New-Object System.IO.BinaryWriter $stream
    try {
      $writer.Write([UInt32]40)                 # biSize
      $writer.Write([Int32]$size)               # biWidth
      $writer.Write([Int32]($size * 2))         # biHeight（图标是 XOR + AND 两倍高）
      $writer.Write([UInt16]1)                  # biPlanes
      $writer.Write([UInt16]32)                 # biBitCount
      $writer.Write([UInt32]0)                  # biCompression = BI_RGB
      $writer.Write([UInt32]($stride * $size))  # biSizeImage
      $writer.Write([Int32]0); $writer.Write([Int32]0)
      $writer.Write([UInt32]0); $writer.Write([UInt32]0)
      # DIB 自下而上：反着写行
      for ($row = $size - 1; $row -ge 0; $row--) {
        $writer.Write($pixels, $row * $stride, $stride)
      }
      $writer.Write($maskBytes)
      return ,$stream.ToArray()
    } finally {
      $writer.Dispose()
      $stream.Dispose()
    }
  }

  $payloads = @()
  foreach ($file in $setFiles) {
    $image = [System.Drawing.Image]::FromFile($file)
    try { $size = $image.Width } finally { $image.Dispose() }
    # 小尺寸用 DIB（兼容 LoadIcon / 托盘等老路径），256 用 PNG（体积小、系统从 Vista 起支持）
    $bytes = if ($size -ge 256) { [System.IO.File]::ReadAllBytes($file) } else { New-DibEntry $file $size }
    $payloads += [PSCustomObject]@{ Size = $size; Bytes = $bytes }
  }

  $ico = New-Object System.IO.MemoryStream
  $writer = New-Object System.IO.BinaryWriter $ico
  try {
    $writer.Write([UInt16]0)                 # reserved
    $writer.Write([UInt16]1)                 # type = icon
    $writer.Write([UInt16]$payloads.Count)   # count
    $offset = 6 + 16 * $payloads.Count
    foreach ($item in $payloads) {
      # 256 在目录项里写 0（ICO 规范约定）
      $dim = if ($item.Size -ge 256) { 0 } else { $item.Size }
      $writer.Write([Byte]$dim)              # width
      $writer.Write([Byte]$dim)              # height
      $writer.Write([Byte]0)                 # palette
      $writer.Write([Byte]0)                 # reserved
      $writer.Write([UInt16]1)               # planes
      $writer.Write([UInt16]32)              # bit count
      $writer.Write([UInt32]$item.Bytes.Length)
      $writer.Write([UInt32]$offset)
      $offset += $item.Bytes.Length
    }
    foreach ($item in $payloads) { $writer.Write([byte[]]$item.Bytes) }
    [System.IO.File]::WriteAllBytes($iconPath, $ico.ToArray())
  } finally {
    $writer.Dispose()
    $ico.Dispose()
  }
} elseif ($needIcon) {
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

Write-Host "[2/4] 打包页面与 WebView2Loader.dll（内嵌成单文件资源）"
# page.pack 容器：magic "SPPACK1" + u32 文件数 + 每项（u16 路径长度 / 路径 / u32 大小 / 数据），
# 路径用 UTF-8 的 '/' 分隔，C++ 侧直接按字节写盘，不依赖 zip/解压库。
function New-PagePack([string]$sourceDir, [string]$outFile) {
  $entries = New-Object 'System.Collections.Generic.List[object]'
  foreach ($file in (Get-ChildItem -LiteralPath $sourceDir -Recurse -File)) {
    $relative = $file.FullName.Substring($sourceDir.Length + 1).Replace('\', '/')
    $entries.Add([pscustomobject]@{
      Path = $relative
      Bytes = [System.IO.File]::ReadAllBytes($file.FullName)
    })
  }
  $stream = New-Object System.IO.MemoryStream
  $writer = New-Object System.IO.BinaryWriter $stream
  try {
    $writer.Write([System.Text.Encoding]::ASCII.GetBytes('SPPACK1'))
    $writer.Write([UInt32]$entries.Count)
    foreach ($entry in $entries) {
      $pathBytes = [System.Text.Encoding]::UTF8.GetBytes($entry.Path)
      $writer.Write([UInt16]$pathBytes.Length)
      $writer.Write($pathBytes)
      $writer.Write([UInt32]$entry.Bytes.Length)
      $writer.Write($entry.Bytes)
    }
    $writer.Flush()
  } finally {
    $writer.Dispose()
    $stream.Dispose()
  }
  [System.IO.File]::WriteAllBytes($outFile, $stream.ToArray())
}

$packFile = Join-Path $nativeDir 'page.pack'
New-PagePack $pageDir $packFile
Write-Host ("      page.pack：" + [math]::Round((Get-Item -LiteralPath $packFile).Length / 1KB, 1) + " KB")

$loaderSource = Join-Path $webview2 'build\native\x64\WebView2Loader.dll'
$packedLoader = Join-Path $nativeDir 'w2loader.dll'
if (-not (Test-Path -LiteralPath $loaderSource)) { throw "找不到 WebView2Loader.dll：$loaderSource" }
Copy-Item -LiteralPath $loaderSource -Destination $packedLoader -Force

Write-Host "[2/4] 编译资源（图标 + 清单 + 页面 + Loader）"
$resObject = Join-Path $objDir 'starpage.res.o'
& $windres --codepage=65001 -I $nativeDir -O coff (Join-Path $nativeDir 'app.rc') $resObject
if ($LASTEXITCODE -ne 0) { throw "windres 编译资源失败" }

Write-Host "[3/4] 编译并链接 StarPage.exe"
$sources = @(
  (Join-Path $nativeDir 'main.cpp'),
  (Join-Path $nativeDir 'store.cpp'),
  (Join-Path $nativeDir 'cloud.cpp'),
  (Join-Path $nativeDir 'webview_host.cpp'),
  (Join-Path $sharedSrc 'util.cpp')
)
$defines = @(
  '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
  '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00'
)
$exePath = Join-Path $outDir 'StarPage.exe'
$arguments = @(
  '-std=c++17', '-O2', '-s', '-mwindows', '-finput-charset=utf-8', '-fexec-charset=utf-8',
  '-Wall', '-Wextra', '-Wno-unknown-pragmas', '-Wno-unused-parameter'
) + $defines + @(
  '-I', $nativeDir, '-I', $root, '-I', $sharedSrc, '-I', $includeDir
) + $sources + @(
  $resObject, '-o', $exePath,
  '-lole32', '-loleaut32', '-luuid', '-luser32', '-lgdi32',
  '-lshell32', '-lshlwapi', '-lcomctl32', '-ldwmapi', '-lwinhttp', '-ladvapi32'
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
