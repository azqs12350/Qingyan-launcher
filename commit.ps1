[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8

# ============================================================
# 提交脚本：一键 git add + commit + 可选 push
# ============================================================

# ---------- 定位 git ----------
function Find-GitExe {
    $w = where.exe git 2>$null
    if ($w) { return ($w -split "`n")[0].Trim() }
    foreach ($p in @(
        'C:\Program Files\Git\cmd\git.exe',
        'C:\Program Files (x86)\Git\cmd\git.exe',
        "$env:LOCALAPPDATA\Programs\Git\cmd\git.exe"
    )) {
        if (Test-Path -LiteralPath $p) { return $p }
    }
    return $null
}

$repoRoot = Split-Path -LiteralPath $MyInvocation.MyCommand.Path
$git = Find-GitExe
if (-not $git) { Write-Host "[ERROR] 找不到 git.exe" -ForegroundColor Red; exit 1 }

function Invoke-Git {
    param([string[]]$ArgList, [switch]$Capture)
    if ($Capture) {
        $output = & $git --no-pager -C $repoRoot @ArgList 2>&1
        $script:_gitExit = $LASTEXITCODE
        return ($output | Out-String)
    } else {
        & $git --no-pager -C $repoRoot @ArgList 2>&1
        $script:_gitExit = $LASTEXITCODE
    }
}

function Write-Section([string]$Title) {
    Write-Host ""
    Write-Host ("=" * 56) -ForegroundColor Cyan
    Write-Host "  $Title" -ForegroundColor Cyan
    Write-Host ("=" * 56) -ForegroundColor Cyan
}

Write-Section "0. 环境检查"
Write-Host "  仓库:   $repoRoot" -ForegroundColor Gray
Write-Host "  Git:    $git" -ForegroundColor Gray
$top = Invoke-Git -ArgList @('rev-parse', '--show-toplevel') -Capture
if ($script:_gitExit -ne 0) { Write-Host "[ERROR] 不是 git 仓库" -ForegroundColor Red; exit 1 }
Write-Host "  状态:   有效 git 仓库" -ForegroundColor Green

Write-Section "1. 当前改动"
$status = Invoke-Git -ArgList @('status', '--short') -Capture
if ([string]::IsNullOrWhiteSpace($status)) {
    Write-Host "  working tree 干净，没有需要提交的改动" -ForegroundColor Green
    Write-Host "  Nothing to commit — 脚本退出" -ForegroundColor Yellow
    exit 0
}
$lines = ($status -split "`n") | Where-Object { $_.Trim() -ne '' }
Write-Host "  共 $($lines.Count) 项变动:" -ForegroundColor Yellow
$lines | ForEach-Object { Write-Host "    $_" -ForegroundColor Gray }

Write-Section "2. git add"
Invoke-Git -ArgList @('add', '-A')
if ($script:_gitExit -ne 0) { Write-Host "[ERROR] git add 失败" -ForegroundColor Red; exit 1 }
Write-Host "  [OK] git add -A 完成" -ForegroundColor Green

$cached = Invoke-Git -ArgList @('diff', '--cached', '--name-only') -Capture
if ([string]::IsNullOrWhiteSpace($cached)) { Write-Host "  没有暂存的文件（可能全部被 .gitignore 排除）"; exit 0 }
$cachedFiles = @($cached -split "`n" | Where-Object { $_.Trim() -ne '' }).Count
Write-Host "  已暂存 $cachedFiles 个文件" -ForegroundColor Gray

Write-Section "3. git commit"
$ts = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'
Write-Host "  输入提交说明（直接回车则用默认 '$ts'）:" -ForegroundColor Yellow
$msg = Read-Host "  commit message"
if ([string]::IsNullOrWhiteSpace($msg)) { $msg = "chore: update at $ts"; Write-Host "  使用默认说明: $msg" -ForegroundColor Gray }

Invoke-Git -ArgList @('commit', '-m', $msg)
if ($script:_gitExit -ne 0) { Write-Host "[ERROR] git commit 失败" -ForegroundColor Red; exit 1 }
Write-Host "  [OK] commit 成功" -ForegroundColor Green

Write-Section "4. git push"
$remotes = (Invoke-Git -ArgList @('remote') -Capture).Trim()
if ([string]::IsNullOrWhiteSpace($remotes)) {
    Write-Host "  未配置远程仓库，跳过 push" -ForegroundColor Yellow
    Write-Host "  推送前: git remote add origin <url> && git push -u origin main" -ForegroundColor Gray
} else {
    Write-Host "  已配置远程:" -ForegroundColor Gray
    Invoke-Git -ArgList @('remote', '-v') | ForEach-Object { Write-Host "    $_" -ForegroundColor Gray }
    Write-Host ""
    Write-Host "  输入 y 推送，其他键跳过: " -ForegroundColor Yellow -NoNewline
    $ans = Read-Host
    if ($ans -eq 'y' -or $ans -eq 'Y') {
        Invoke-Git -ArgList @('push')
        if ($script:_gitExit -ne 0) { Write-Host "[WARN] git push 失败，请手动处理" -ForegroundColor Red }
        else { Write-Host "  [OK] push 成功" -ForegroundColor Green }
    } else { Write-Host "  已跳过 push" -ForegroundColor Gray }
}

Write-Section "完成"
$head = (Invoke-Git -ArgList @('log', '-1', '--oneline') -Capture).Trim()
Write-Host "  最新提交: $head" -ForegroundColor Green
Write-Host ""
Write-Host "  全部完成 ✨" -ForegroundColor Cyan
