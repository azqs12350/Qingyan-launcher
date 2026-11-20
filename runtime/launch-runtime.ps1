# 清砚共享 Python 运行时引导（由 init-runtime.cmd / 修复运行环境.cmd 调用）
# 负责中文提示与失败后的按键等待，实际逻辑在 init-runtime.ps1 中
# 参数：-Repair    修复模式（按 requirements.lock 重装依赖）
#       -Force     转发给 init-runtime.ps1
#       -Fast      转发给 init-runtime.ps1
#       --dry-run  仅打印解析后的路径，不执行任何操作

$Repair = $false
$Forward = @()
foreach ($a in $args) {
  if ($a -ieq '-Repair') { $Repair = $true } else { $Forward += [string]$a }
}

$RuntimeDir = $PSScriptRoot
$Ps1 = Join-Path $RuntimeDir 'init-runtime.ps1'
$Py = Join-Path $RuntimeDir 'python\python.exe'
$PowerShellExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'

function Wait-KeyPress {
  Write-Host ''
  try { $null = $Host.UI.RawUI.ReadKey('NoEcho,IncludeKeyDown') } catch { $null = Read-Host }
}

$DryRun = $false
foreach ($a in $Forward) { if ($a -ieq '--dry-run') { $DryRun = $true } }

if ($DryRun) {
  Write-Host "[dry-run] RUNTIME_DIR=$RuntimeDir"
  Write-Host "[dry-run] PYTHON=$Py"
  Write-Host "[dry-run] PS1=$Ps1"
  if (Test-Path -LiteralPath $Ps1) {
    Write-Host '[dry-run] init-runtime.ps1 found'
    exit 0
  }
  Write-Host '[dry-run] init-runtime.ps1 missing'
  exit 0
}

if (-not (Test-Path -LiteralPath $Ps1)) {
  Write-Host '[runtime] 未找到 init-runtime.ps1，运行时目录不完整。'
  Wait-KeyPress
  exit 1
}

& $PowerShellExe -NoProfile -ExecutionPolicy Bypass -File $Ps1 @Forward
$code = $LASTEXITCODE
if ($code -ne 0) {
  Write-Host ''
  if ($Repair) {
    Write-Host '[runtime] 修复失败，请根据上方提示处理。'
  } else {
    Write-Host '[runtime] 初始化失败，请根据上方提示处理。'
  }
  Wait-KeyPress
  exit $code
}

if ($Repair) {
  Write-Host ''
  Write-Host '[runtime] 依赖已按 requirements.lock 重装完成。'
  Wait-KeyPress
}

exit 0
