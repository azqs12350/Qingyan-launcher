# 星页服务端：按系统版本自动下载合适的 Node.js（免安装 zip 版，解压到本目录 node\）
#   Windows 10 / Server 2016 及以上 → 最新 LTS
#   Windows 8.1 / Server 2012 R2      → Node 18（最后一个支持这批系统的版本）
param([switch]$Force)

$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$dest = Join-Path $root 'node'
$nodeExe = Join-Path $dest 'node.exe'

if ((Test-Path $nodeExe) -and -not $Force) {
  Write-Host "[INFO] Node.js already present: $nodeExe"
  exit 0
}

$os = [Environment]::OSVersion.Version
$modern = ($os.Major -gt 10) -or ($os.Major -eq 10 -and $os.Build -ge 14393)
Write-Host "[INFO] OS version: $($os.ToString())"

if ($os.Major -eq 6 -and $os.Minor -lt 3) {
  Write-Host '[ERROR] This Windows version is too old for Node.js 18.'
  Write-Host '        Please use Windows Server 2012 R2 or newer.'
  exit 1
}

Write-Host '[INFO] Resolving Node.js version ...'
$index = Invoke-RestMethod -Uri 'https://nodejs.org/dist/index.json' -UseBasicParsing
if ($modern) {
  $pick = $index | Where-Object { $_.lts -ne $false } | Select-Object -First 1
} else {
  $pick = $index | Where-Object { $_.version -like 'v18.*' } | Select-Object -First 1
}
if (-not $pick) {
  Write-Host '[ERROR] Cannot resolve a suitable Node.js version.'
  exit 1
}

$version = $pick.version
$zipName = "node-$version-win-x64.zip"
$url = "https://nodejs.org/dist/$version/$zipName"
$tmpZip = Join-Path $env:TEMP $zipName
$tmpDir = Join-Path $env:TEMP ("starpage-node-" + [Guid]::NewGuid().ToString('N'))

Write-Host "[INFO] Downloading $url"
Invoke-WebRequest -Uri $url -OutFile $tmpZip -UseBasicParsing

Write-Host '[INFO] Extracting ...'
Expand-Archive -Path $tmpZip -DestinationPath $tmpDir -Force
$inner = Join-Path $tmpDir ("node-$version-win-x64")
if (-not (Test-Path (Join-Path $inner 'node.exe'))) {
  Write-Host '[ERROR] Unexpected archive layout.'
  exit 1
}

if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
Move-Item -Path $inner -Destination $dest
Remove-Item $tmpZip -Force -ErrorAction SilentlyContinue
Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue

Write-Host "[OK] Node.js installed: $nodeExe"
& $nodeExe -v
