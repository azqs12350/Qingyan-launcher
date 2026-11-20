param(
  [Parameter(Mandatory = $true)][string]$Source,
  [Parameter(Mandatory = $true)][string]$ProjectDir,
  [double]$CropRatio = 0.62
)

Add-Type -AssemblyName System.Drawing

$sizes = @(256, 128, 64, 48, 32, 24, 16)

function Sharpen-Bitmap([System.Drawing.Bitmap]$bmp, [double]$amount) {
  if ($amount -le 0) { return }
  $w = $bmp.Width
  $h = $bmp.Height
  $rect = New-Object System.Drawing.Rectangle 0, 0, $w, $h
  $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadWrite, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $stride = $data.Stride
  $bytes = New-Object byte[] ($stride * $h)
  [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
  $source = $bytes.Clone()
  for ($y = 1; $y -lt $h - 1; $y++) {
    for ($x = 1; $x -lt $w - 1; $x++) {
      $i = $y * $stride + $x * 4
      for ($c = 0; $c -lt 3; $c++) {
        $center = [double]$source[$i + $c]
        $sum = 0.0
        foreach ($dy in -1, 0, 1) {
          foreach ($dx in -1, 0, 1) {
            if ($dx -ne 0 -or $dy -ne 0) {
              $j = ($y + $dy) * $stride + ($x + $dx) * 4
              $sum += [double]$source[$j + $c]
            }
          }
        }
        $average = $sum / 8.0
        $value = $center + $amount * ($center - $average)
        if ($value -lt 0) { $value = 0 }
        if ($value -gt 255) { $value = 255 }
        $bytes[$i + $c] = [byte]$value
      }
    }
  }
  [System.Runtime.InteropServices.Marshal]::Copy($bytes, 0, $data.Scan0, $bytes.Length)
  $bmp.UnlockBits($data)
}

function New-Resized([System.Drawing.Image]$img, [int]$size, [double]$sharpen, [System.Drawing.Rectangle]$crop) {
  $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
  $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
  $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
  $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
  $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
  if ($crop -and $crop.Width -gt 0) {
    $target = New-Object System.Drawing.Rectangle 0, 0, $size, $size
    $g.DrawImage($img, $target, $crop, [System.Drawing.GraphicsUnit]::Pixel)
  } else {
    $g.DrawImage($img, 0, 0, $size, $size)
  }
  $g.Dispose()
  if ($sharpen -gt 0) { Sharpen-Bitmap $bmp $sharpen }
  return $bmp
}

# 1. 源图裁剪到画面主体，作为 1024 主图
$srcImage = [System.Drawing.Image]::FromFile($Source)
$master = New-Object System.Drawing.Bitmap 1024, 1024, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($master)
$g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
$g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
$g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
$g.Clear([System.Drawing.Color]::White)

$cropSide = [int]($srcImage.Width * $CropRatio)
$cropX = [int](($srcImage.Width - $cropSide) / 2)
$cropY = [int](($srcImage.Height - $cropSide) / 2)
$cropRect = New-Object System.Drawing.Rectangle $cropX, $cropY, $cropSide, $cropSide
$destRect = New-Object System.Drawing.Rectangle 0, 0, 1024, 1024
$g.DrawImage($srcImage, $destRect, $cropRect, [System.Drawing.GraphicsUnit]::Pixel)
$g.Dispose()

# 2. 小尺寸直接从主图裁剪屏幕主体绘制（避免 16/24/32 缩小成虚斑）
$smallCrop = New-Object System.Drawing.Rectangle 174, 140, 676, 676

# 3. 多尺寸 PNG（小尺寸轻度锐化，避免发虚）
$sizesDir = Join-Path $ProjectDir 'build\iconsizes'
New-Item -ItemType Directory -Force -Path $sizesDir | Out-Null
foreach ($s in $sizes) {
  $amount = 0
  if ($s -le 16) { $amount = 0.65 }
  elseif ($s -le 24) { $amount = 0.5 }
  elseif ($s -le 32) { $amount = 0.32 }
  elseif ($s -le 48) { $amount = 0.15 }
  $crop = $null
  if ($s -le 32) { $crop = $smallCrop }
  $bmp = New-Resized $master $s $amount $crop
  $bmp.Save((Join-Path $sizesDir ("icon-{0}.png" -f $s)), [System.Drawing.Imaging.ImageFormat]::Png)
  $bmp.Dispose()
}

# 3. 窗口图标与托盘图标
$buildDir = Join-Path $ProjectDir 'build'
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$master.Save((Join-Path $buildDir 'icon.png'), [System.Drawing.Imaging.ImageFormat]::Png)

$appIcon = New-Resized $master 256 0
$appIcon.Save((Join-Path $ProjectDir 'assets\icon.png'), [System.Drawing.Imaging.ImageFormat]::Png)
$appIcon.Dispose()

foreach ($t in @(32, 24, 16)) {
  $amount = if ($t -le 16) { 0.65 } elseif ($t -le 24) { 0.5 } else { 0.32 }
  $crop = $null
  if ($t -le 32) { $crop = $smallCrop }
  $bmp = New-Resized $master $t $amount $crop
  $name = "tray-{0}.png" -f $t
  $bmp.Save((Join-Path (Join-Path $ProjectDir 'assets') $name), [System.Drawing.Imaging.ImageFormat]::Png)
  $bmp.Dispose()
}
Copy-Item (Join-Path $ProjectDir 'assets\tray-32.png') (Join-Path $ProjectDir 'assets\tray.png') -Force

$master.Dispose()
$srcImage.Dispose()
Write-Output 'icon assets rebuilt: 16/24/32/48/64/128/256'
