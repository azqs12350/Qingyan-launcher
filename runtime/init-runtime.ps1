# 清砚 · 共享 Python 运行时初始化 / 修复
#
# 设计：项目内 runtime\python 是一份完整 CPython 3.11.8（含 Tcl/Tk），
# 连点器（Clicker）、重复检测（Dedupe）、视频下载器（video）等工具共用同一个解释器和 Lib\site-packages。
# 所有路径均由脚本自身位置推导，换盘符、换目录、换电脑后仍可用。
#
# 用法：
#   runtime\init-runtime.cmd           一键初始化（缺依赖时自动安装）
#   runtime\init-runtime.cmd -Force    强制按 requirements.lock 重装全部依赖
#   runtime\init-runtime.cmd -Fast     只做快速健康检查（启动脚本使用）

[CmdletBinding()]
param(
  [switch]$Force,
  [switch]$Fast
)

$ErrorActionPreference = 'Stop'

$RuntimeDir = $PSScriptRoot
$PyDir = Join-Path $RuntimeDir 'python'
$Py = Join-Path $PyDir 'python.exe'
$ReqDir = Join-Path $RuntimeDir 'requirements'
$LockFile = Join-Path $RuntimeDir 'requirements.lock'
$ReadyFile = Join-Path $RuntimeDir 'ready.json'
$CheckScript = Join-Path $RuntimeDir 'check_imports.py'
$Mirror = 'https://pypi.tuna.tsinghua.edu.cn/simple'
$PythonMinor = '3.11'
$PythonFull = '3.11.8'

function Write-Step([string]$Text) {
  Write-Host "[runtime] $Text"
}

function Fail([string]$Text) {
  Write-Host "[runtime] ERROR: $Text" -ForegroundColor Red
  exit 1
}

# 读取解释器版本；失败返回 $null
function Get-PythonVersion([string]$Exe) {
  try {
    $out = & $Exe -c "import sys; print('%d.%d.%d' % sys.version_info[:3])" 2>$null
    if ($LASTEXITCODE -eq 0 -and $out) { return ("$out").Trim() }
  } catch {
  }
  return $null
}

function Test-Pip([string]$Exe) {
  try {
    & $Exe -m pip --version 2>&1 | Out-Null
    return ($LASTEXITCODE -eq 0)
  } catch {
    return $false
  }
}

# 从本机已有的 3.11 安装复制一份完整解释器（含 Tcl/Tk，不含第三方 site-packages）
function Find-LocalPython311 {
  try {
    $out = & py -3.11 -c "import sys; print(sys.prefix)" 2>$null
    if ($LASTEXITCODE -eq 0 -and $out) {
      $prefix = ("$out").Trim()
      if (Test-Path (Join-Path $prefix 'python.exe')) { return $prefix }
    }
  } catch {
  }

  $candidates = @(
    (Join-Path $env:LOCALAPPDATA 'Programs\Python\Python311'),
    'C:\Python311',
    'C:\Program Files\Python311'
  )
  foreach ($path in $candidates) {
    if ($path -and (Test-Path (Join-Path $path 'python.exe'))) { return $path }
  }
  return $null
}

# 用官方安装包把完整的 3.11.8（含 pip / Tcl-Tk）静默装进 runtime\python
function Install-PythonFromOfficial {
  $installer = Join-Path $env:TEMP ("python-{0}-amd64.exe" -f $PythonFull)
  $url = "https://www.python.org/ftp/python/{0}/python-{0}-amd64.exe" -f $PythonFull

  if (-not (Test-Path $installer)) {
    Write-Step "downloading $url"
    try {
      [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
      Invoke-WebRequest -Uri $url -OutFile $installer -UseBasicParsing
    } catch {
      Fail "无法下载 Python 安装包（$url）。请手动安装 Python 3.11，或把一份 3.11 安装目录复制到 runtime\python 后重试。"
    }
  }

  Write-Step "installing CPython $PythonFull into $PyDir"
  New-Item -ItemType Directory -Force -Path $PyDir | Out-Null
  $installerArgs = @(
    '/quiet', 'InstallAllUsers=0', "TargetDir=`"$PyDir`"",
    'Include_pip=1', 'Include_tcltk=1', 'Include_test=0', 'Include_doc=0',
    'Include_tools=0', 'Include_launcher=0', 'AssociateFiles=0',
    'Shortcuts=0', 'PrependPath=0', 'CompileAll=0'
  )
  $proc = Start-Process -FilePath $installer -ArgumentList $installerArgs -Wait -PassThru
  if ($proc.ExitCode -ne 0 -and $proc.ExitCode -ne 3010) {
    Fail "Python 安装包返回 $($proc.ExitCode)，环境未建立。"
  }
}

# ---------------------------------------------------------------- 1. 解释器
$rebuilt = $false
if (-not (Test-Path $Py)) {
  Write-Step "python.exe 缺失，开始重建解释器"
  $base = Find-LocalPython311
  if ($base) {
    Write-Step "复用本机 CPython: $base"
    New-Item -ItemType Directory -Force -Path $PyDir | Out-Null
    $excludes = @(
      (Join-Path $base 'Doc'),
      (Join-Path $base 'Tools'),
      (Join-Path $base 'include'),
      (Join-Path $base 'Lib\test'),
      (Join-Path $base 'Lib\site-packages'),
      '__pycache__'
    )
    robocopy $base $PyDir /E /XD @excludes /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { Fail "复制本机 Python 失败（robocopy $LASTEXITCODE）。" }
  } else {
    Install-PythonFromOfficial
  }
  $rebuilt = $true
}

if (-not (Test-Path $Py)) { Fail "重建后仍未找到 $Py。" }

$version = Get-PythonVersion $Py
if (-not $version) { Fail "无法运行 $Py，文件可能已损坏，请删除 runtime\python 后重新初始化。" }
if (-not $version.StartsWith($PythonMinor)) {
  Fail "当前解释器是 Python $version，但依赖轮子只支持 $PythonMinor.x。请删除 runtime\python 后重新运行本脚本。"
}

# ------------------------------------------------------------------- 2. pip
if (-not (Test-Pip $Py)) {
  Write-Step "pip 缺失，使用 ensurepip 修复"
  & $Py -m ensurepip --upgrade 2>&1 | Out-Null
  if (-not (Test-Pip $Py)) { Fail "pip 无法使用，请检查 runtime\python 是否完整。" }
}

# ------------------------------------------------------- 3. 快速模式 / 自检
$ready = (Test-Path $ReadyFile) -and
  (Test-Path (Join-Path $PyDir 'Lib\site-packages\PyQt5')) -and
  (Test-Path (Join-Path $PyDir 'Lib\site-packages\cv2'))

if ($Fast -and $ready -and -not $rebuilt) {
  Write-Step "Python $version 已就绪"
  exit 0
}

Write-Step "自检关键导入（Clicker / Dedupe）"
& $Py $CheckScript
$checkCode = $LASTEXITCODE

if ($Force -or $checkCode -ne 0) {
  if ($Force) { Write-Step "强制重装依赖" } else { Write-Step "检测到缺失依赖，开始安装" }

  $pipArgs = @(
    '-m', 'pip', 'install', '--no-warn-script-location', '--disable-pip-version-check',
    '-i', $Mirror
  )
  if (Test-Path $LockFile) {
    $pipArgs += @('-r', $LockFile)
  } else {
    $pipArgs += @(
      '-r', (Join-Path $ReqDir 'clicker.txt'),
      '-r', (Join-Path $ReqDir 'dedupe.txt'),
      '-r', (Join-Path $ReqDir 'video.txt')
    )
  }

  & $Py @pipArgs
  if ($LASTEXITCODE -ne 0) {
    Fail "依赖安装失败。请检查网络或 runtime\requirements 下的清单；如需更换镜像，可先手动执行:`n  `"$Py`" -m pip install -i https://pypi.org/simple -r `"$LockFile`""
  }

  # 首次装好依赖后补一份 lock，方便换机时精确复现
  if (-not (Test-Path $LockFile)) {
    Write-Step "生成 requirements.lock"
    & $Py -m pip freeze --disable-pip-version-check | Set-Content -LiteralPath $LockFile -Encoding ASCII
  }

  Write-Step "安装完成，重新自检"
  & $Py $CheckScript
  $checkCode = $LASTEXITCODE
}

if ($checkCode -ne 0) {
  Fail "仍有导入失败（见上方 MISSING 列表）。可运行 runtime\修复运行环境.cmd 强制重装。"
}

# ------------------------------------------------------------- 4. 就绪标记
$info = [ordered]@{
  ok        = $true
  python    = $version
  updatedAt = (Get-Date).ToString('yyyy-MM-ddTHH:mm:ss')
}
$info | ConvertTo-Json | Set-Content -LiteralPath $ReadyFile -Encoding UTF8

Write-Step "运行环境就绪：Python $version，依赖位于 runtime\python\Lib\site-packages"
exit 0
