# 清砚完整便携版打包（含视频下载器运行时与全部外部工具）
# 产物：package\out\清砚便携完整版.zip
#
# 与精简版 build-package.ps1 的区别：
#   1. 额外带上 video（含 yt-dlp / ffmpeg）、runtime（python + ms-playwright）、extern 全部工具
#   2. 输出 zip 目录包而不是单文件自解压 exe（体积 1 GB 级以上，自解压不现实）
#   3. 附带 启动清砚.cmd，负责把 PLAYWRIGHT_BROWSERS_PATH 指到包内 runtime\ms-playwright
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$pkgRoot = $PSScriptRoot
$repoRoot = Split-Path $pkgRoot -Parent
$stage = Join-Path $pkgRoot 'stage-full'
$outDir = Join-Path $pkgRoot 'out'
$zipPath = Join-Path $outDir '清砚便携完整版.zip'
$appDataApps = Join-Path $env:APPDATA '清砚\apps'

function Copy-Rel([string]$fromRel, [string]$toRel) {
    $src = Join-Path $repoRoot $fromRel
    if (-not (Test-Path -LiteralPath $src)) { throw "缺少文件：$fromRel" }
    $dst = Join-Path $stage $toRel
    $dstDir = Split-Path $dst -Parent
    if (-not (Test-Path -LiteralPath $dstDir)) { New-Item -ItemType Directory -Path $dstDir -Force | Out-Null }
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

# 整目录同步（robocopy 比 Copy-Item 快得多，也吃得住长路径）
function Sync-Tree([string]$fromRel, [string]$toRel, [string[]]$excludeFiles = @(), [string[]]$excludeDirs = @()) {
    $src = Join-Path $repoRoot $fromRel
    if (-not (Test-Path -LiteralPath $src)) { throw "缺少目录：$fromRel" }
    $dst = if ($toRel) { Join-Path $stage $toRel } else { $stage }
    if (-not (Test-Path -LiteralPath $dst)) { New-Item -ItemType Directory -Path $dst -Force | Out-Null }
    $roboArgs = @($src, $dst, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/R:1', '/W:1')
    if ($excludeFiles.Count -gt 0) { $roboArgs += '/XF'; $roboArgs += $excludeFiles }
    if ($excludeDirs.Count -gt 0) { $roboArgs += '/XD'; $roboArgs += $excludeDirs }
    robocopy @roboArgs | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "复制目录失败（robocopy $LASTEXITCODE）：$fromRel" }
}

Write-Host '[1/7] 清理暂存目录'
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage -Force | Out-Null

Write-Host '[2/7] 复制启动器与自研工具'
Copy-Rel 'bin\QingYan.exe' 'bin\QingYan.exe'
Copy-Rel 'bin\WebView2Loader.dll' 'bin\WebView2Loader.dll'
foreach ($file in 'index.html', 'app.js', 'bridge.js', 'styles.css') {
    Copy-Rel "src\renderer\$file" "src\renderer\$file"
}
Copy-Rel 'assets\icon.png' 'assets\icon.png'
Get-ChildItem -LiteralPath (Join-Path $repoRoot 'assets\icons') -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring((Join-Path $repoRoot 'assets').Length).TrimStart('\')
    Copy-Rel ("assets\" + $rel) ("assets\" + $rel)
}

Copy-Rel 'StarPage\bin\StarPage.exe' 'StarPage\bin\StarPage.exe'
Copy-Rel 'StarPage\bin\WebView2Loader.dll' 'StarPage\bin\WebView2Loader.dll'
Copy-Rel 'Monitor\bin\Monitor.exe' 'Monitor\bin\Monitor.exe'
Copy-Rel 'MemClean\bin\MemClean.exe' 'MemClean\bin\MemClean.exe'
Copy-Rel 'MemClean\bin\WebView2Loader.dll' 'MemClean\bin\WebView2Loader.dll'
Copy-Rel 'MemClean\config.json' 'MemClean\config.json'
Copy-Rel 'Cleaner\bin\Cleaner.exe' 'Cleaner\bin\Cleaner.exe'
Copy-Rel 'Cleaner\data\dir-map.json' 'Cleaner\data\dir-map.json'
Copy-Rel 'Clicker\bin\Clicker.exe' 'Clicker\bin\Clicker.exe'
Copy-Rel 'Clicker\bin\WebView2Loader.dll' 'Clicker\bin\WebView2Loader.dll'
Copy-Rel 'Clicker\assets\icon.ico' 'Clicker\assets\icon.ico'
Copy-Rel 'Dedupe\bin\Dedupe.exe' 'Dedupe\bin\Dedupe.exe'
Copy-Rel 'Dedupe\bin\WebView2Loader.dll' 'Dedupe\bin\WebView2Loader.dll'
Copy-Rel 'Dedupe\config.json' 'Dedupe\config.json'
Copy-Rel 'Optimize\bin\Optimize.exe' 'Optimize\bin\Optimize.exe'
Copy-Rel 'Optimize\qingyan_theme.json' 'Optimize\qingyan_theme.json'

# 三个工具的界面页从 exe 上一级的 src 读取，必须随包带
foreach ($tool in 'Clicker', 'Dedupe', 'MemClean') {
    Get-ChildItem -LiteralPath (Join-Path $repoRoot "$tool\src") -Recurse -File | ForEach-Object {
        $rel = $_.FullName.Substring((Join-Path $repoRoot "$tool\src").Length).TrimStart('\')
        Copy-Rel ("$tool\src\" + $rel) ("$tool\src\" + $rel)
    }
}

Write-Host '[3/7] 复制 GeZi / 视频下载器 / Python 运行时 / 外部工具（体积大，稍等）'

# GeZi：按 GeZi\bin 结构放，条目直接指向里面的 exe
$geZiSrc = Join-Path $repoRoot 'extern\GeZi'
if (-not (Test-Path -LiteralPath $geZiSrc)) { throw '缺少 extern\GeZi' }
Get-ChildItem -LiteralPath $geZiSrc -File | Where-Object { $_.Name -ne 'GeZi.log' } | ForEach-Object {
    Copy-Rel ("extern\GeZi\" + $_.Name) ("GeZi\bin\" + $_.Name)
}

# 视频下载器：exe + tools(yt-dlp/ffmpeg) + 三个 playwright 脚本
Copy-Rel 'video\bin\video.exe' 'video\bin\video.exe'
Sync-Tree 'video\tools' 'video\tools'
foreach ($py in 'playwright_parser.py', 'playwright_web_scan.py', 'pw_launch.py') {
    Copy-Rel ("video\" + $py) ("video\" + $py)
}

# Python 运行时：解释器 + site-packages + playwright 浏览器，放在 video 的上一级（backend.cpp 的查找顺序）
Sync-Tree 'runtime\python' 'runtime\python'
Sync-Tree 'runtime\ms-playwright' 'runtime\ms-playwright'
Sync-Tree 'runtime\requirements' 'runtime\requirements'
foreach ($f in 'init-runtime.ps1', 'init-runtime.cmd', 'check_imports.py', 'requirements.lock', 'ready.json', '修复运行环境.cmd') {
    if (Test-Path -LiteralPath (Join-Path $repoRoot "runtime\$f")) { Copy-Rel "runtime\$f" "runtime\$f" }
}

# 外部工具：整目录外带，保留原文件名（条目里按相对路径引用）；GeZi 已在上面单独处理
Sync-Tree 'extern' 'extern' @('*.log', 'GeZi.log') @('GeZi')

Write-Host '[4/7] 生成便携数据目录与 15 个条目'
# id -> 相对路径 / 启动类型；名称、备注、排序、收藏沿用本机已有条目
$spec = @(
    @{ id = '2c9fba77'; relative = 'StarPage';    type = 'source' },
    @{ id = '14606a2c'; relative = 'Monitor';     type = 'source' },
    @{ id = '4b1271e7'; relative = 'video';       type = 'source' },
    @{ id = '30ad200b'; relative = 'GeZi\bin\GeZi-download.exe'; type = 'exe' },
    @{ id = '1f03a1ba'; relative = 'extern\Motrix-2.4.3-win\Motrix.exe'; type = 'exe' },
    @{ id = '53dd7efd'; relative = 'MemClean';    type = 'source' },
    @{ id = '4738a2fe'; relative = 'Cleaner';     type = 'source' },
    @{ id = '6f2b68b3'; relative = 'Clicker';     type = 'source' },
    @{ id = 'c8ffd7cf'; relative = 'Dedupe';      type = 'source' },
    @{ id = '9bfa1e13'; relative = 'Optimize';    type = 'source' },
    @{ id = '7c707e0d'; relative = 'extern\ClearTools.exe'; type = 'exe' },
    @{ id = 'd1de0e22'; relative = 'extern\cpuz_x64.exe';  type = 'exe' },
    @{ id = '3e0a30af'; relative = 'extern\optimizerDuck-Windows-x64-2.29.0.exe'; type = 'exe' },
    @{ id = '91ac9f3d'; relative = 'extern\疏窗文件管理器_1.0.exe'; type = 'exe' },
    @{ id = '5bead54f'; relative = 'extern\QuickMemoryTestOK_5.61_x64\QuickMemoryTestOK_x64_p.exe'; type = 'exe' }
)

$missing = @()
foreach ($item in $spec) {
    $target = Join-Path $stage $item.relative
    if (-not (Test-Path -LiteralPath $target)) { $missing += $item.relative }

    $dir = Join-Path $stage ("data\apps\" + $item.id)
    New-Item -ItemType Directory -Path $dir -Force | Out-Null

    # 沿用本机条目里的展示信息
    $name = ''; $note = ''; $favorite = $false; $order = 0; $addedAt = '2026-12-07T00:00:00.000Z'
    $srcMeta = Join-Path $appDataApps ($item.id + '\meta.json')
    if (Test-Path -LiteralPath $srcMeta) {
        $old = Get-Content -LiteralPath $srcMeta -Raw -Encoding UTF8 | ConvertFrom-Json
        $name = [string]$old.name
        $note = [string]$old.note
        $favorite = [bool]$old.favorite
        $order = [int]$old.order
        if ($old.addedAt) { $addedAt = [string]$old.addedAt }
    }
    if (-not $name) { $name = [System.IO.Path]::GetFileNameWithoutExtension($item.relative) }

    $meta = [ordered]@{
        name           = $name
        path           = ''
        relative       = $item.relative
        launchType     = $item.type
        args           = ''
        note           = $note
        favorite       = $favorite
        addedAt        = $addedAt
        lastLaunchedAt = ''
        order          = $order
    }
    $json = $meta | ConvertTo-Json -Depth 4
    [System.IO.File]::WriteAllText((Join-Path $dir 'meta.json'), $json, (New-Object System.Text.UTF8Encoding($false)))

    $iconSrc = Join-Path $appDataApps ($item.id + '\icon.png')
    if (Test-Path -LiteralPath $iconSrc) {
        Copy-Item -LiteralPath $iconSrc -Destination (Join-Path $dir 'icon.png') -Force
    } else {
        Write-Host ("      警告：$name 缺少图标")
    }
}
if ($missing.Count -gt 0) { throw ("以下条目指向的文件未打进包：" + ($missing -join '; ')) }

Write-Host '[5/7] 写启动器与说明'
# 启动器托管脚本：把 Playwright 浏览器路径指到包内，子进程（video.exe → python）会继承
$launcherCmd = @"
@echo off
setlocal
set "PLAYWRIGHT_BROWSERS_PATH=%~dp0runtime\ms-playwright"
start "" "%~dp0bin\QingYan.exe"
endlocal
"@
$launcherCmd = $launcherCmd -replace "`r`n", "`n" -replace "`n", "`r`n"
[System.IO.File]::WriteAllText((Join-Path $stage '启动清砚.cmd'), $launcherCmd, (New-Object System.Text.ASCIIEncoding))

$readme = @"
清砚 完整便携版
================

启动方式
--------
双击 启动清砚.cmd（推荐）。
它会把 PLAYWRIGHT_BROWSERS_PATH 指向包内的 runtime\ms-playwright，
视频下载器的「网页抓取」功能依赖这个路径。

直接双击 bin\QingYan.exe 也能打开，主界面和其它工具都正常，
只有视频下载器的网页抓取会去默认位置找浏览器（找不到就尝试联网下载）。

目标电脑要求
------------
Windows 10/11 x64，需要 WebView2 运行时（装了 Edge 的系统一般已经自带）。

目录说明
--------
bin\                清砚主程序
src\renderer\       主界面页面
assets\             图标
StarPage  Monitor  MemClean  Cleaner  Clicker  Dedupe  Optimize
                    自研工具，各自 bin\ 下是可执行文件
video\              视频下载器（bin\video.exe + tools 里的 yt-dlp / ffmpeg）
runtime\python\     视频下载器用的 Python 3.11 解释器和依赖
runtime\ms-playwright\  Playwright 使用的无头 Chromium
extern\             Motrix、CPU-Z、Optimizer Duck、ClearTools、疏窗文件管理器、QuickMemoryTestOK
GeZi\bin\           GeZi 下载器
data\               便携数据目录（条目、设置、日志都写在这里）

说明：包里存在 data 目录，所以设置不会写到 %APPDATA%，
换机器、换盘符都能直接用；删掉整个目录就卸载干净。
"@
$readme = $readme -replace "`r`n", "`n" -replace "`n", "`r`n"
[System.IO.File]::WriteAllText((Join-Path $stage '使用说明.txt'), $readme, (New-Object System.Text.UTF8Encoding($true)))

Write-Host '[6/7] 压缩（Fastest，约 1 GB，需要几分钟）'
if (-not (Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Path $outDir -Force | Out-Null }
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
$sw = [System.Diagnostics.Stopwatch]::StartNew()
[System.IO.Compression.ZipFile]::CreateFromDirectory($stage, $zipPath, [System.IO.Compression.CompressionLevel]::Fastest, $false)
$sw.Stop()

Write-Host '[7/7] 完成'
$stageSize = (Get-ChildItem -LiteralPath $stage -Recurse -File | Measure-Object Length -Sum).Sum
$stageCount = (Get-ChildItem -LiteralPath $stage -Recurse -File | Measure-Object).Count
$zipSize = (Get-Item -LiteralPath $zipPath).Length
Write-Host ("      载荷原始：{0:N1} MB / {1} 个文件" -f ($stageSize / 1MB), $stageCount)
Write-Host ("      压缩后：  {0:N1} MB" -f ($zipSize / 1MB))
Write-Host ("      耗时：    {0:N1} 分钟" -f $sw.Elapsed.TotalMinutes)
Write-Host ("      输出：    {0}" -f $zipPath)
