#Requires -Version 5.1
<#
  清砚 · 启动脚本
  用法：
    .\启动清砚.ps1              启动（已在运行则把它唤到前台）
    .\启动清砚.ps1 -Build       先编译再启动
    .\启动清砚.ps1 -DryRun      只打印解析结果，不启动
#>
param(
  [switch]$Build,
  [switch]$DryRun
)

$ErrorActionPreference = 'Stop'

function Write-Step([string]$text) { Write-Host "[清砚] $text" }

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$exePath = Join-Path $root 'bin\QingYan.exe'
$loaderPath = Join-Path $root 'bin\WebView2Loader.dll'

if ($DryRun) {
  Write-Host "[dry-run] APP_DIR=$root"
  Write-Host "[dry-run] LAUNCHER_EXE=$exePath"
  if (Test-Path -LiteralPath $exePath) { Write-Host '[dry-run] launcher binary found' }
  else { Write-Host '[dry-run] launcher binary missing, -Build would compile it' }
  if (Test-Path -LiteralPath $loaderPath) { Write-Host '[dry-run] WebView2Loader.dll found' }
  else { Write-Host '[dry-run] WebView2Loader.dll missing' }
  exit 0
}

if ($Build -or -not (Test-Path -LiteralPath $exePath)) {
  $builder = Join-Path $root 'build-launcher.ps1'
  if (-not (Test-Path -LiteralPath $builder)) {
    throw "找不到编译脚本：$builder"
  }
  Write-Step '未找到可执行文件，开始编译…'
  try {
    & $builder
  } catch {
    throw "编译失败：$($_.Exception.Message)"
  }
  if ($LASTEXITCODE -ne 0) { throw '编译失败，请查看上方输出' }
}

if (-not (Test-Path -LiteralPath $exePath)) {
  throw "可执行文件仍缺失：$exePath"
}

# WebView2Loader.dll 必须与 exe 同目录
if (-not (Test-Path -LiteralPath $loaderPath)) {
  Write-Step '缺少 WebView2Loader.dll，尝试从编译目录补齐…'
  $candidates = @(
    (Join-Path $root 'bin\obj\WebView2Loader.dll'),
    'E:\toolchains\webview2\build\native\x64\WebView2Loader.dll'
  )
  $source = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
  if ($source) {
    Copy-Item -LiteralPath $source -Destination $loaderPath -Force
    Write-Step "已复制 WebView2Loader.dll：$source"
  } else {
    Write-Step '警告：WebView2Loader.dll 缺失，启动可能失败，请先运行 build-launcher.cmd'
  }
}

# WebView2 运行时探测（缺失时给出明确提示，避免白窗口）
$runtimeKeys = @(
  'HKLM:\SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}',
  'HKLM:\SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}',
  'HKCU:\SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}'
)
$hasRuntime = $false
foreach ($key in $runtimeKeys) {
  if (Test-Path -LiteralPath $key) {
    $version = (Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue).pv
    if ($version -and $version -ne '0.0.0.0') { $hasRuntime = $true; break }
  }
}
if (-not $hasRuntime) {
  Write-Step '未检测到 WebView2 运行时，界面可能无法显示。安装地址：https://developer.microsoft.com/microsoft-edge/webview2/'
}

# 已在运行则以激活方式再拉一次：程序内部会向前台已有窗口发送唤醒消息
$running = Get-Process -Name 'QingYan' -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 }
try {
  Start-Process -FilePath $exePath -WorkingDirectory (Join-Path $root 'bin')
  if ($running) { Write-Step "已在运行，已把窗口唤到前台（PID $($running[0].Id)）" }
  else { Write-Step '已启动' }
} catch {
  throw "启动失败：$($_.Exception.Message)"
}
