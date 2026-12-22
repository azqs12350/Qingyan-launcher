# 由原始素材（白底/透明纸飞机）合成 1024 圆角卡面图标 build\icon.png
# 用法：powershell -ExecutionPolicy Bypass -File make-icon.ps1 [-Source 源图路径]
param(
  [string]$Source = (Join-Path $PSScriptRoot 'icon-source.png')
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Source)) { throw "找不到素材图：$Source" }
$out = Join-Path $PSScriptRoot 'icon.png'

Add-Type -AssemblyName System.Drawing
$src = [System.Drawing.Bitmap]::FromFile($Source)
try {
  # 素材是浅底上的白纸飞机，直接放深色底会只剩白雾阴影，
  # 因此统一衬一张 1024 的浅色圆角卡面，小尺寸下也有轮廓可辨。
  $canvasSize = 1024
  $inset = 18
  $radius = 205
  $canvas = New-Object System.Drawing.Bitmap $canvasSize, $canvasSize
  $g = [System.Drawing.Graphics]::FromImage($canvas)
  try {
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)

    $rect = New-Object System.Drawing.RectangleF $inset, $inset, ($canvasSize - 2 * $inset), ($canvasSize - 2 * $inset)
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $radius * 2
    $path.AddArc($rect.X, $rect.Y, $d, $d, 180, 90)
    $path.AddArc($rect.Right - $d, $rect.Y, $d, $d, 270, 90)
    $path.AddArc($rect.Right - $d, $rect.Bottom - $d, $d, $d, 0, 90)
    $path.AddArc($rect.X, $rect.Bottom - $d, $d, $d, 90, 90)
    $path.CloseFigure()

    $bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush $rect, `
      ([System.Drawing.Color]::FromArgb(255, 255, 255, 255)), `
      ([System.Drawing.Color]::FromArgb(255, 235, 240, 249)), 55
    $g.FillPath($bg, $path)
    $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(80, 104, 124, 158)), 3
    $g.DrawPath($pen, $path)

    # 素材里的主体范围（换素材时按需调整）
    $srcRect = New-Object System.Drawing.Rectangle 204, 364, 1156, 968
    $targetW = 860
    $targetH = $targetW * $srcRect.Height / $srcRect.Width
    $dest = New-Object System.Drawing.RectangleF `
      (($canvasSize - $targetW) / 2), (($canvasSize - $targetH) / 2 - 34), $targetW, $targetH
    $g.DrawImage($src, $dest, $srcRect, [System.Drawing.GraphicsUnit]::Pixel)
  } finally {
    $g.Dispose(); $canvas.Save($out, [System.Drawing.Imaging.ImageFormat]::Png); $canvas.Dispose()
    if ($bg) { $bg.Dispose() }
    if ($pen) { $pen.Dispose() }
    if ($path) { $path.Dispose() }
  }
} finally { $src.Dispose() }

Write-Host "已生成图标母版：$out（重新运行 build-dedupe.ps1 即会重做多尺寸 ICO）"
