# 把清砚 + 自研工具 + GeZi 下载器打成一个自解压 EXE
# 产物：package\out\清砚便携版.exe
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$pkgRoot = $PSScriptRoot
$repoRoot = Split-Path $pkgRoot -Parent
$stage = Join-Path $pkgRoot 'stage'
$outDir = Join-Path $pkgRoot 'out'
$zipPath = Join-Path $pkgRoot 'payload.zip'
$outExe = Join-Path $outDir '清砚便携版.exe'
$appDataApps = Join-Path $env:APPDATA '清砚\apps'

function Copy-Rel([string]$fromRel, [string]$toRel) {
    $src = Join-Path $repoRoot $fromRel
    if (-not (Test-Path -LiteralPath $src)) { throw "缺少文件：$fromRel" }
    $dst = Join-Path $stage $toRel
    $dstDir = Split-Path $dst -Parent
    if (-not (Test-Path -LiteralPath $dstDir)) { New-Item -ItemType Directory -Path $dstDir -Force | Out-Null }
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

Write-Host '[1/5] 清理并汇总运行文件'
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage -Force | Out-Null

# 启动器本体
Copy-Rel 'bin\QingYan.exe' 'bin\QingYan.exe'
Copy-Rel 'bin\WebView2Loader.dll' 'bin\WebView2Loader.dll'

# 前端页面
foreach ($file in 'index.html', 'app.js', 'bridge.js', 'styles.css') {
    Copy-Rel "src\renderer\$file" "src\renderer\$file"
}

# 图标素材（只带运行时用到的 icons 套图与 icon.png；icons-design 是设计源文件，不进包）
Copy-Rel 'assets\icon.png' 'assets\icon.png'
Get-ChildItem -LiteralPath (Join-Path $repoRoot 'assets\icons') -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring((Join-Path $repoRoot 'assets').Length).TrimStart('\')
    Copy-Rel ("assets\" + $rel) ("assets\" + $rel)
}

# 自研工具（保留 <工具>\bin\<工具>.exe 结构，启动器按目录名找 exe）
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
# Clicker / Dedupe / MemClean 的界面从 exe 上一级的 src 读取（内嵌不了，必须随包带）
Get-ChildItem -LiteralPath (Join-Path $repoRoot 'Clicker\src') -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring((Join-Path $repoRoot 'Clicker\src').Length).TrimStart('\')
    Copy-Rel ("Clicker\src\" + $rel) ("Clicker\src\" + $rel)
}
Copy-Rel 'Dedupe\bin\Dedupe.exe' 'Dedupe\bin\Dedupe.exe'
Copy-Rel 'Dedupe\bin\WebView2Loader.dll' 'Dedupe\bin\WebView2Loader.dll'
Copy-Rel 'Dedupe\config.json' 'Dedupe\config.json'
Get-ChildItem -LiteralPath (Join-Path $repoRoot 'Dedupe\src') -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring((Join-Path $repoRoot 'Dedupe\src').Length).TrimStart('\')
    Copy-Rel ("Dedupe\src\" + $rel) ("Dedupe\src\" + $rel)
}
Get-ChildItem -LiteralPath (Join-Path $repoRoot 'MemClean\src') -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring((Join-Path $repoRoot 'MemClean\src').Length).TrimStart('\')
    Copy-Rel ("MemClean\src\" + $rel) ("MemClean\src\" + $rel)
}
Copy-Rel 'Optimize\bin\Optimize.exe' 'Optimize\bin\Optimize.exe'
Copy-Rel 'Optimize\qingyan_theme.json' 'Optimize\qingyan_theme.json'

# GeZi 下载器：外部程序按 GeZi\bin 结构放，启动器取该目录下第一个 exe
$geZiSrc = Join-Path $repoRoot 'extern\GeZi'
if (-not (Test-Path -LiteralPath $geZiSrc)) { throw '缺少 extern\GeZi' }
Get-ChildItem -LiteralPath $geZiSrc -File | Where-Object { $_.Name -ne 'GeZi.log' } | ForEach-Object {
    Copy-Rel ("extern\GeZi\" + $_.Name) ("GeZi\bin\" + $_.Name)
}

Write-Host '[2/5] 生成便携数据目录与条目'
$entries = @(
    @{ id = '2c9fba77'; name = '星页';   relative = 'StarPage'; note = '星页 · 本地笔记';     favorite = $true;  order = 0 }
    @{ id = '14606a2c'; name = '监控器'; relative = 'Monitor';  note = '监控器 · 桌面性能悬浮窗'; favorite = $false; order = 1 }
    @{ id = '53dd7efd'; name = '内存清理'; relative = 'MemClean'; note = '内存清理 · 一键释放运行内存'; favorite = $false; order = 2 }
    @{ id = '4738a2fe'; name = '清匣';   relative = 'Cleaner';  note = '清匣 · 空间清理';       favorite = $false; order = 3 }
    @{ id = '6f2b68b3'; name = '连点器'; relative = 'Clicker';  note = '连点器 · 鼠标自动点击'; favorite = $false; order = 4 }
    @{ id = 'c8ffd7cf'; name = '重复检测'; relative = 'Dedupe'; note = '重复检测 · 图片/视频去重'; favorite = $false; order = 5 }
    @{ id = '9bfa1e13'; name = '系统优化'; relative = 'Optimize'; note = '系统优化 · 重装脚本合集'; favorite = $false; order = 6 }
    @{ id = '30ad200b'; name = 'GeZi 下载器'; relative = 'GeZi'; note = '外部 · 下载工具';      favorite = $false; order = 7 }
)

foreach ($entry in $entries) {
    $dir = Join-Path $stage ("data\apps\" + $entry.id)
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    $meta = [ordered]@{
        name           = $entry.name
        path           = ''
        relative       = $entry.relative
        launchType     = 'source'
        args           = ''
        note           = $entry.note
        favorite       = $entry.favorite
        addedAt        = '2026-12-07T00:00:00.000Z'
        lastLaunchedAt = ''
        order          = $entry.order
    }
    $metaJson = $meta | ConvertTo-Json -Depth 4
    [System.IO.File]::WriteAllText((Join-Path $dir 'meta.json'), $metaJson, (New-Object System.Text.UTF8Encoding($false)))

    $iconSrc = Join-Path $appDataApps ($entry.id + '\icon.png')
    if (Test-Path -LiteralPath $iconSrc) {
        Copy-Item -LiteralPath $iconSrc -Destination (Join-Path $dir 'icon.png') -Force
    } else {
        Write-Host ("      " + $entry.name + " 缺少 128px 图标，跳过")
    }
}

Write-Host '[3/5] 压缩载荷'
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
[System.IO.Compression.ZipFile]::CreateFromDirectory($stage, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)
$zipSize = (Get-Item -LiteralPath $zipPath).Length

Write-Host '[4/5] 生成引导程序'
$stamp = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.Substring(0, 16)
$template = [System.IO.File]::ReadAllText((Join-Path $pkgRoot 'stub\Program.cs'), [System.Text.Encoding]::UTF8)
$source = $template.Replace('%%STAMP%%', $stamp)
$tempCs = Join-Path $pkgRoot 'stub\_generated.cs'
[System.IO.File]::WriteAllText($tempCs, $source, (New-Object System.Text.UTF8Encoding($true)))

$csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $csc)) { throw '找不到 csc.exe' }
if (-not (Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Path $outDir -Force | Out-Null }
if (Test-Path -LiteralPath $outExe) { Remove-Item -LiteralPath $outExe -Force }

& $csc /nologo /target:winexe /platform:anycpu /optimize+ /codepage:65001 `
    /win32icon:"$(Join-Path $repoRoot 'build\icon.ico')" `
    "/resource:$zipPath,QingYanPayload" `
    /r:System.dll /r:System.Core.dll /r:System.Windows.Forms.dll `
    /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll `
    /out:"$outExe" "$tempCs" | Out-Host
Remove-Item -LiteralPath $tempCs -Force -ErrorAction SilentlyContinue

if (-not (Test-Path -LiteralPath $outExe)) { throw '引导程序编译失败' }

Write-Host '[5/5] 完成'
$stageSize = (Get-ChildItem -LiteralPath $stage -Recurse -File | Measure-Object Length -Sum).Sum
$exeSize = (Get-Item -LiteralPath $outExe).Length
Write-Host ("      载荷原始：{0:N1} MB" -f ($stageSize / 1MB))
Write-Host ("      压缩载荷：{0:N1} MB" -f ($zipSize / 1MB))
Write-Host ("      最终 EXE：{0:N1} MB" -f ($exeSize / 1MB))
Write-Host ("      输出位置：{0}" -f $outExe)
