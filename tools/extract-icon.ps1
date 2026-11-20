$ErrorActionPreference = "Stop"
$exe = $env:EXE_PATH
$out = $env:OUT_PATH
if (-not $exe -or -not $out) { Write-Error "Missing env"; exit 1 }
if (-not (Test-Path -LiteralPath $exe)) { Write-Error "Not found: $exe"; exit 1 }
Add-Type -AssemblyName System.Drawing

$TARGET_SIZE = 128

$icon = [System.Drawing.Icon]::ExtractAssociatedIcon($exe)
if (-not $icon) { Write-Error "No icon in: $exe"; exit 1 }
try {
  # ToBitmap gives the icon at its embedded size (e.g. 32x32)
  $src = $icon.ToBitmap()
  # Resize to TARGET_SIZE with high quality interpolation
  $dst = New-Object System.Drawing.Bitmap($TARGET_SIZE, $TARGET_SIZE)
  try {
    $g = [System.Drawing.Graphics]::FromImage($dst)
    try {
      $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
      $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
      $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
      $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
      $g.DrawImage($src, 0, 0, $TARGET_SIZE, $TARGET_SIZE)
    } finally {
      $g.Dispose()
    }
    $dir = [System.IO.Path]::GetDirectoryName($out)
    if ($dir) { [System.IO.Directory]::CreateDirectory($dir) | Out-Null }
    $dst.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
  } finally {
    $dst.Dispose()
  }
} finally {
  $src.Dispose()
  $icon.Dispose()
}
exit 0