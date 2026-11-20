param()

$ErrorActionPreference = 'SilentlyContinue'

$root = Split-Path -Parent $PSScriptRoot
$out  = Join-Path $root 'dist'

# 1. read productName from package.json (UTF-8 safe)
$pkg  = Get-Content -LiteralPath (Join-Path $root 'package.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$name = $pkg.build.productName
if (-not $name) { $name = $pkg.productName }
if (-not $name) { $name = 'app' }

# 2. rename win-unpacked -> productName
$src = Join-Path $out 'win-unpacked'
$dst = Join-Path $out $name
if (Test-Path -LiteralPath $src) {
    if (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Recurse -Force }
    Move-Item -LiteralPath $src -Destination $dst
    Write-Output "[OK] Output folder: $dst"
} elseif (Test-Path -LiteralPath $dst) {
    Write-Output "[OK] Output folder: $dst"
} else {
    Write-Output "[WARN] No output folder found in $out"
}

# 3. remove builder-debug.yml
$dbg = Join-Path $out 'builder-debug.yml'
if (Test-Path -LiteralPath $dbg) {
    Remove-Item -LiteralPath $dbg -Force
    Write-Output "[OK] Removed builder-debug.yml"
}

# 4. report main exe
$exe = Join-Path $dst "$name.exe"
if (Test-Path -LiteralPath $exe) {
    $mb = [math]::Round((Get-Item -LiteralPath $exe).Length / 1MB, 1)
    Write-Output "[OK] Main exe:      $exe  ($mb MB)"
} else {
    Get-ChildItem -LiteralPath $dst -Filter *.exe | ForEach-Object {
        Write-Output "[OK] Main exe:      $($_.FullName)"
    }
}
