<#
.SYNOPSIS
    StarPage 客户端源码单向同步（源目录只读）：E:\分析任务\StarPage -> E:\综合软件\StarPage。

.DESCRIPTION
    只读源：E:\分析任务\StarPage 只作为读取来源，脚本不会在源目录里创建、覆盖或删除任何文件。
    星页以后的改动只在项目内副本中进行（默认 E:\综合软件\StarPage）。
    本脚本把只读源里的客户端文件比对/补齐到项目副本，并清理副本里的依赖、产物和缓存。
    - 同步范围：main.js、preload.js、package.json、package-lock.json、.gitignore、
      启动.bat、src/、build/（build 里只有 icon.png 打包图标，属于资源而非产物）。
    - 默认排除：node_modules、dist、.git、server、logs/log、cache/caches、tmp/temp，
      以及 *.log、*.zip、*.7z、*.rar、*.tar、*.gz、*.tgz、*.tmp、*.bak、*.old、
      *.exe、*.msi、*.asar、*.blockmap、Thumbs.db、.DS_Store。
    - 同步前打印“新增 / 覆盖 / 删除 / 清理”的完整清单和数量，默认只预览；
      加 -Apply 后仍需输入 YES 才真正执行。
      内容不同且目标文件比源新时，默认保留目标（列为 [保留]），不覆盖。
      项目副本中已经改过的同名文件会出现在 [覆盖]/[保留] 清单里，确认前请核对；
      不想覆盖就直接回车取消。
    - 删除项（目标多出的文件、垃圾）一律移到回收站，不直接擦除。
    - 路径都可通过参数覆盖，换机器或换目录后无需改脚本内部逻辑。

.EXAMPLE
    # 预览（默认，不修改任何文件）
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\sync-starpage.ps1

.EXAMPLE
    # 执行同步（会先打印清单，再要求输入 YES）
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\sync-starpage.ps1 -Apply

.EXAMPLE
    # 自定义路径
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\sync-starpage.ps1 `
        -Source 'D:\StarPage' -Target 'E:\综合软件\StarPage' -Apply
#>
[CmdletBinding()]
param(
    [string]$Source = 'E:\分析任务\StarPage',
    [string]$Target = '',
    [switch]$Apply
)

$ErrorActionPreference = 'Stop'

if (-not $Target) {
    $Target = Join-Path (Split-Path -Parent $PSScriptRoot) 'StarPage'
}

# 同步范围：只搬这些顶层条目
$includeEntries = @(
    'main.js',
    'preload.js',
    'package.json',
    'package-lock.json',
    '.gitignore',
    '启动.bat',
    'src',
    'build'
)

# 任意层级出现这些目录名都跳过 / 清理
$excludedDirNames = @(
    'node_modules', 'dist', '.git', 'server',
    'logs', 'log', 'cache', 'caches', '.cache',
    'tmp', 'temp'
)

# 这些扩展名视为产物、日志、缓存或压缩包
$excludedExtensions = @(
    '.log', '.zip', '.7z', '.rar', '.tar', '.gz', '.tgz',
    '.tmp', '.cache', '.bak', '.old',
    '.exe', '.msi', '.asar', '.blockmap'
)

$excludedFileNames = @('Thumbs.db', '.DS_Store')

function Test-ExcludedFile {
    param([string]$Name)

    if ($excludedFileNames -contains $Name) { return $true }
    if ($excludedDirNames -contains $Name) { return $true }

    $extension = [IO.Path]::GetExtension($Name)
    if (-not $extension) { return $false }
    return $excludedExtensions -contains $extension.ToLowerInvariant()
}

function Get-RelativePath {
    param([string]$Root, [string]$FullName)

    return $FullName.Substring($Root.Length + 1)
}

function Add-DirectoryFiles {
    param(
        [string]$Directory,
        [System.Collections.Generic.List[object]]$Files,
        [System.Collections.Generic.List[object]]$Junk
    )

    $pending = New-Object System.Collections.Generic.Stack[string]
    $pending.Push($Directory)

    while ($pending.Count -gt 0) {
        $current = $pending.Pop()
        foreach ($item in Get-ChildItem -LiteralPath $current -Force) {
            if ($item.PSIsContainer) {
                if ($excludedDirNames -contains $item.Name) {
                    if ($null -ne $Junk) { $Junk.Add($item) }
                    continue
                }
                $pending.Push($item.FullName)
            } elseif (Test-ExcludedFile $item.Name) {
                if ($null -ne $Junk) { $Junk.Add($item) }
            } else {
                $Files.Add($item)
            }
        }
    }
}

function Get-SourceFiles {
    param([string]$Root)

    $files = New-Object System.Collections.Generic.List[object]

    foreach ($entry in $includeEntries) {
        $path = Join-Path $Root $entry
        if (-not (Test-Path -LiteralPath $path)) { continue }

        $item = Get-Item -LiteralPath $path -Force
        if ($item.PSIsContainer) {
            Add-DirectoryFiles -Directory $item.FullName -Files $files -Junk $null
        } elseif (-not (Test-ExcludedFile $item.Name)) {
            $files.Add($item)
        }
    }

    return $files
}

function Test-InScope {
    param([string]$Relative)

    $first = $Relative.Split('\')[0]
    return $includeEntries -contains $first
}

function Test-ContentEqual {
    param([string]$Left, [string]$Right)

    return (Get-FileHash -LiteralPath $Left -Algorithm MD5).Hash -eq (Get-FileHash -LiteralPath $Right -Algorithm MD5).Hash
}

function Move-ToRecycleBin {
    param([System.IO.FileSystemInfo]$Item)

    if ($Item.PSIsContainer) {
        [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteDirectory(
            $Item.FullName,
            [Microsoft.VisualBasic.FileIO.UIOption]::OnlyErrorDialogs,
            [Microsoft.VisualBasic.FileIO.RecycleOption]::SendToRecycleBin
        )
    } else {
        [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteFile(
            $Item.FullName,
            [Microsoft.VisualBasic.FileIO.UIOption]::OnlyErrorDialogs,
            [Microsoft.VisualBasic.FileIO.RecycleOption]::SendToRecycleBin
        )
    }
}

if (-not (Test-Path -LiteralPath $Source -PathType Container)) {
    throw "源目录不存在：$Source"
}

$sourceRoot = (Resolve-Path -LiteralPath $Source).Path.TrimEnd('\')
$targetRoot = $Target.TrimEnd('\')

# 只读源保护：目标不能等于源，也不能位于源目录内部，确保脚本永不写入源
$sourceFull = [IO.Path]::GetFullPath($sourceRoot).TrimEnd('\')
$targetFull = [IO.Path]::GetFullPath($targetRoot).TrimEnd('\')
if ($targetFull -ieq $sourceFull -or $targetFull.StartsWith($sourceFull + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw "目标目录位于只读源目录内（或与源相同），为避免写入源目录，脚本已停止：$targetFull"
}

Add-Type -AssemblyName Microsoft.VisualBasic

# 源文件清单：相对路径（不区分大小写）-> 完整路径
$sourceMap = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::OrdinalIgnoreCase)
foreach ($file in Get-SourceFiles -Root $sourceRoot) {
    $sourceMap[(Get-RelativePath -Root $sourceRoot -FullName $file.FullName)] = $file
}

# 目标清单：全部非垃圾文件 + 任意层级的垃圾项
$targetFiles = New-Object System.Collections.Generic.List[object]
$targetJunk = New-Object System.Collections.Generic.List[object]
if (Test-Path -LiteralPath $targetRoot) {
    Add-DirectoryFiles -Directory $targetRoot -Files $targetFiles -Junk $targetJunk
}

$create = New-Object System.Collections.Generic.List[string]
$overwrite = New-Object System.Collections.Generic.List[string]
$kept = New-Object System.Collections.Generic.List[string]
$delete = New-Object System.Collections.Generic.List[string]
$junk = New-Object System.Collections.Generic.List[string]

foreach ($entry in $sourceMap.GetEnumerator()) {
    $dest = Join-Path $targetRoot $entry.Key
    if (-not (Test-Path -LiteralPath $dest)) {
        $create.Add($entry.Key)
        continue
    }
    if (Test-Path -LiteralPath $dest -PathType Container) {
        throw "目标位置与源文件冲突（同名目录）：$($entry.Key)"
    }
    if (-not (Test-ContentEqual -Left $entry.Value.FullName -Right $dest)) {
        $destItem = Get-Item -LiteralPath $dest -Force
        if ($destItem.LastWriteTime -gt $entry.Value.LastWriteTime) {
            # 项目副本里的文件更新，可能是后来的改动，默认保留
            $kept.Add($entry.Key)
        } else {
            $overwrite.Add($entry.Key)
        }
    }
}

foreach ($file in $targetFiles) {
    $relative = Get-RelativePath -Root $targetRoot -FullName $file.FullName
    if (-not (Test-InScope $relative)) { continue }
    if (-not $sourceMap.ContainsKey($relative)) {
        $delete.Add($relative)
    }
}

foreach ($item in $targetJunk) {
    $junk.Add((Get-RelativePath -Root $targetRoot -FullName $item.FullName))
}

$total = $create.Count + $overwrite.Count + $delete.Count + $junk.Count

Write-Host "源目录：$sourceRoot"
Write-Host "目标目录：$targetRoot"
Write-Host "新增 $($create.Count) 个，覆盖 $($overwrite.Count) 个，保留 $($kept.Count) 个（目标较新），删除 $($delete.Count) 个，清理垃圾 $($junk.Count) 项。"

if ($total -eq 0 -and $kept.Count -eq 0) {
    Write-Host '目标已与源一致，无需操作。'
    return
}

if ($create.Count -gt 0) {
    Write-Host ''
    Write-Host '[新增]'
    $create | Sort-Object | ForEach-Object { Write-Host "  + $_" }
}

if ($overwrite.Count -gt 0) {
    Write-Host ''
    Write-Host '[覆盖]'
    $overwrite | Sort-Object | ForEach-Object { Write-Host "  ~ $_" }
}

if ($kept.Count -gt 0) {
    Write-Host ''
    Write-Host '[保留]（目标文件比源新，可能是在项目内做的改动，不覆盖）'
    $kept | Sort-Object | ForEach-Object { Write-Host "  = $_" }
}

if ($delete.Count -gt 0) {
    Write-Host ''
    Write-Host '[删除]（目标多出、源中不存在，移到回收站）'
    $delete | Sort-Object | ForEach-Object { Write-Host "  - $_" }
}

if ($junk.Count -gt 0) {
    Write-Host ''
    Write-Host '[清理]（依赖/产物/日志/缓存/压缩包，移到回收站）'
    $junk | Sort-Object | ForEach-Object { Write-Host "  x $_" }
}

if ($total -eq 0) {
    Write-Host ''
    Write-Host '没有需要新增、覆盖、删除或清理的内容。'
    return
}

Write-Host ''

if (-not $Apply) {
    Write-Host '预览模式：未修改任何文件。确认清单无误后加 -Apply 执行。'
    return
}

$answer = Read-Host '输入 YES 确认执行以上操作（直接回车取消）'
if ($answer -ne 'YES') {
    Write-Host '已取消，未修改任何文件。'
    return
}

foreach ($relative in $create) {
    $dest = Join-Path $targetRoot $relative
    $parent = Split-Path -Parent $dest
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    Copy-Item -LiteralPath $sourceMap[$relative].FullName -Destination $dest -Force
}

foreach ($relative in $overwrite) {
    Copy-Item -LiteralPath $sourceMap[$relative].FullName -Destination (Join-Path $targetRoot $relative) -Force
}

foreach ($relative in $delete) {
    Move-ToRecycleBin -Item (Get-Item -LiteralPath (Join-Path $targetRoot $relative) -Force)
}

foreach ($relative in $junk) {
    Move-ToRecycleBin -Item (Get-Item -LiteralPath (Join-Path $targetRoot $relative) -Force)
}

Write-Host "完成：新增 $($create.Count)，覆盖 $($overwrite.Count)，删除 $($delete.Count)，清理 $($junk.Count)。"
