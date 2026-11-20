# 清砚 Optimize 启动器（由 启动Optimize.cmd 调用）
# 使用 ..\runtime 下的共享 Python 运行时
# 参数：-DryRun  仅打印解析后的路径，不启动程序
param([switch]$DryRun)

$AppDir  = $PSScriptRoot
$Runtime = [System.IO.Path]::GetFullPath((Join-Path $AppDir '..\runtime'))
$Py      = Join-Path $Runtime 'python\python.exe'
$Pyw     = Join-Path $Runtime 'python\pythonw.exe'
$Entry   = Join-Path $AppDir 'main.py'
$Init    = Join-Path $Runtime 'init-runtime.cmd'

function Wait-KeyPress {
  Write-Host ''
  try { $null = $Host.UI.RawUI.ReadKey('NoEcho,IncludeKeyDown') } catch { $null = Read-Host }
}

if ($DryRun) {
  Write-Host "[dry-run] APP_DIR=$AppDir"
  Write-Host "[dry-run] RUNTIME=$Runtime"
  Write-Host "[dry-run] PYTHON=$Py"
  Write-Host "[dry-run] PYTHONW=$Pyw"
  Write-Host "[dry-run] ENTRY=$Entry"
  if (Test-Path -LiteralPath $Py) {
    Write-Host '[dry-run] python found'
    exit 0
  }
  Write-Host '[dry-run] python missing, bootstrap would run'
  exit 0
}

if (-not (Test-Path -LiteralPath $Py) -or -not (Test-Path -LiteralPath (Join-Path $Runtime 'ready.json'))) {
  Write-Host '[Optimize] 正在准备共享 Python 环境，首次运行可能需要几分钟...'
  $code = 0
  try { & $Init '-Fast'; $code = $LASTEXITCODE } catch { $code = 1 }
  if ($code -ne 0) {
    Write-Host '[Optimize] 运行环境准备失败。'
    Write-Host '[Optimize] 请先运行 runtime 目录下的 修复运行环境.cmd'
    Wait-KeyPress
    exit 1
  }
}

$Exe = $null
if (Test-Path -LiteralPath $Pyw) {
  $Exe = $Pyw
} elseif (Test-Path -LiteralPath $Py) {
  $Exe = $Py
}

if (-not $Exe) {
  Write-Host '[Optimize] 未找到 runtime\python\pythonw.exe，运行时目录可能不完整。'
  Write-Host '[Optimize] 请运行 runtime 目录下的 修复运行环境.cmd'
  Wait-KeyPress
  exit 1
}

Start-Process -FilePath $Exe -ArgumentList "`"$Entry`"" -WorkingDirectory $AppDir
exit 0
