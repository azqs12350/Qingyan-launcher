# Video Downloader Launcher (QingYan)
# Pure ASCII PowerShell script - invoked by launcher.bat
$ErrorActionPreference = "SilentlyContinue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

# Step 1: Kill stray electron processes
Write-Host "[launch] cleaning up stray electron processes..."
try {
    Get-Process -Name electron -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 600
} catch {}

# Step 2: Resolve paths
$appDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$appDir = $appDir.TrimEnd('\')
$electronCandidates = @(
    (Join-Path $appDir "node_modules\electron\dist\electron.exe"),
    (Join-Path $appDir "..\node_modules\electron\dist\electron.exe")
)

$electronExe = $null
foreach ($c in $electronCandidates) {
    $full = [System.IO.Path]::GetFullPath($c)
    if (Test-Path $full) { $electronExe = $full; break }
}

if (-not $electronExe) {
    Write-Host "[ERROR] electron.exe not found in:"
    foreach ($c in $electronCandidates) { Write-Host "  - $([System.IO.Path]::GetFullPath($c))" }
    exit 2
}

# Verify critical files
$mainJs = Join-Path $appDir "main.js"
if (-not (Test-Path $mainJs)) {
    Write-Host "[ERROR] main.js not found at $mainJs"
    exit 3
}

Write-Host "[launch] electron: $electronExe"
Write-Host "[launch] app dir : $appDir"

# Step 3: Launch
$proc = Start-Process -FilePath $electronExe -ArgumentList $appDir -WorkingDirectory $appDir -PassThru
Write-Host "[launch] started electron PID=$($proc.Id)"

exit 0
