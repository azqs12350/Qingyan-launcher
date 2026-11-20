param(
    [switch]$Force,
    [switch]$DryRun,
    [string]$RemoteName = 'origin'
)

[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8

# ============================================================
# 推送脚本：git push + 常见错误诊断
# ============================================================

# ---------- 定位 git ----------
function Find-GitExe {
    $candidates = @()
    $w = where.exe git 2>$null
    if ($w) { $candidates += ($w -split "`n")[0].Trim() }
    $candidates += @(
        'C:\Program Files\Git\cmd\git.exe',
        'C:\Program Files (x86)\Git\cmd\git.exe',
        "$env:LOCALAPPDATA\Programs\Git\cmd\git.exe"
    )
    foreach ($p in $candidates) {
        if ($p -and (Test-Path -LiteralPath $p)) { return $p }
    }
    return $null
}

$repoRoot = Split-Path -LiteralPath $MyInvocation.MyCommand.Path
$git = Find-GitExe
if (-not $git) {
    Write-Host "[ERROR] 找不到 git.exe，请先安装 Git for Windows" -ForegroundColor Red
    exit 1
}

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

function Stop-WithError([string]$Message) {
    Write-Host ""
    Write-Host "[ERROR] $Message" -ForegroundColor Red
    exit 1
}

# ============================================================
# 1. 环境检查
# ============================================================
Write-Section "0. 环境检查"
Write-Host "  仓库:   $repoRoot" -ForegroundColor Gray
Write-Host "  Git:    $git" -ForegroundColor Gray
Invoke-Git -ArgList @('rev-parse', '--show-toplevel') -Capture | Out-Null
if ($script:_gitExit -ne 0) { Stop-WithError "不是 git 仓库" }

$branch = (Invoke-Git -ArgList @('rev-parse', '--abbrev-ref', 'HEAD') -Capture).Trim()
if ($script:_gitExit -ne 0 -or [string]::IsNullOrWhiteSpace($branch)) { Stop-WithError "无法获取当前分支（可能还没有任何提交）" }
if ($branch -eq 'HEAD') { Stop-WithError "当前处于游离 HEAD 状态，请先切换到一个分支" }
Write-Host "  分支:   $branch" -ForegroundColor Green

# ============================================================
# 2. 远程检查
# ============================================================
Write-Section "1. 远程仓库"
$remoteUrl = (Invoke-Git -ArgList @('remote', 'get-url', $RemoteName) -Capture).Trim()
if ($script:_gitExit -ne 0 -or [string]::IsNullOrWhiteSpace($remoteUrl)) {
    Write-Host "  未配置远程 '$RemoteName'" -ForegroundColor Yellow
    Write-Host ""
    Write-Host "  先执行：" -ForegroundColor Gray
    Write-Host "    git remote add $RemoteName https://github.com/<用户>/<仓库>.git" -ForegroundColor Gray
    Stop-WithError "没有可推送的远程仓库"
}
Write-Host "  远程:   $RemoteName -> $remoteUrl" -ForegroundColor Green

# ============================================================
# 3. 本地状态
# ============================================================
Write-Section "2. 本地状态"
$uncommitted = (Invoke-Git -ArgList @('status', '--porcelain', '-uall') -Capture).Trim()
if (-not [string]::IsNullOrWhiteSpace($uncommitted)) {
    $count = ($uncommitted -split "`n" | Where-Object { $_.Trim() -ne '' }).Count
    Write-Host "  [提示] 有 $count 项未提交的改动，本次推送不包含它们" -ForegroundColor Yellow
    Write-Host "         需要一并推送请先运行 commit.cmd" -ForegroundColor Gray
} else {
    Write-Host "  工作区: 干净" -ForegroundColor Green
}

$head = (Invoke-Git -ArgList @('log', '-1', '--format=%h %s') -Capture).Trim()
Write-Host "  最新提交: $head" -ForegroundColor Gray
$totalCommits = (Invoke-Git -ArgList @('rev-list', '--count', 'HEAD') -Capture).Trim()
Write-Host "  提交总数: $totalCommits" -ForegroundColor Gray

# ---------- 先取一次远程状态，用于显示领先/落后 ----------
$hasUpstream = $false
Invoke-Git -ArgList @('rev-parse', '--abbrev-ref', "$branch@{u}") -Capture | Out-Null
if ($script:_gitExit -eq 0) { $hasUpstream = $true }

if ($hasUpstream) {
    Invoke-Git -ArgList @('fetch', $RemoteName, '--prune') -Capture | Out-Null
    if ($script:_gitExit -eq 0) {
        $ahead  = (Invoke-Git -ArgList @('rev-list', '--count', "@{u}..HEAD") -Capture).Trim()
        $behind = (Invoke-Git -ArgList @('rev-list', '--count', "HEAD..@{u}") -Capture).Trim()
        Write-Host "  待推送: $ahead 条   远程领先: $behind 条" -ForegroundColor DarkCyan
        if ($behind -ne '0') {
            Write-Host "  [提示] 远程有你本地没有的提交，直接推送会被拒绝" -ForegroundColor Yellow
            Write-Host "         先执行: git pull --rebase $RemoteName $branch" -ForegroundColor Gray
        }
    } else {
        Write-Host "  [提示] 拉取远程状态失败（网络或认证问题），继续尝试推送" -ForegroundColor Yellow
    }
} else {
    Write-Host "  该分支尚未关联远程，首次推送将建立跟踪关系" -ForegroundColor DarkCyan
}

# ---------- 代理提示 ----------
$proxyCfg = (Invoke-Git -ArgList @('config', '--get', 'http.proxy') -Capture).Trim()
if ([string]::IsNullOrWhiteSpace($proxyCfg) -and [string]::IsNullOrWhiteSpace($env:HTTPS_PROXY) -and [string]::IsNullOrWhiteSpace($env:HTTP_PROXY)) {
    $sysProxy = Get-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings' -ErrorAction SilentlyContinue
    if ($sysProxy -and $sysProxy.ProxyEnable -eq 1 -and $sysProxy.ProxyServer) {
        Write-Host "  [提示] 系统代理已开启（$($sysProxy.ProxyServer)），但 git 未配置代理" -ForegroundColor Yellow
        Write-Host "         若出现 Connection was reset，可执行：git config http.proxy http://$($sysProxy.ProxyServer)" -ForegroundColor Gray
    }
}

# ============================================================
# 4. 确认并推送
# ============================================================
Write-Section "3. git push"
$pushArgs = @('push')
if (-not $hasUpstream -or $Force) { $pushArgs = @('push', '-u', $RemoteName, $branch) }
if ($Force) { $pushArgs += '--force-with-lease' }

if ($DryRun) {
    Write-Host "  [dry-run] 将执行: git $($pushArgs -join ' ')" -ForegroundColor Yellow
    Write-Host "  未实际推送，退出" -ForegroundColor Gray
    exit 0
}

Write-Host "  即将执行: git $($pushArgs -join ' ')" -ForegroundColor Gray
Write-Host "  输入 y 确认推送，其他键取消: " -ForegroundColor Yellow -NoNewline
$ans = Read-Host
if ($ans -ne 'y' -and $ans -ne 'Y') {
    Write-Host "  已取消，未推送" -ForegroundColor Yellow
    exit 0
}

$pushOut = Invoke-Git -ArgList $pushArgs -Capture
$pushExit = $script:_gitExit
Write-Host $pushOut.TrimEnd()

if ($pushExit -ne 0) {
    Write-Section "推送失败"
    if ($pushOut -match 'Connection was reset|Failed to connect|Could not resolve|timed out|Operation timed out') {
        Write-Host "  原因: 连不上 GitHub（网络/代理问题）" -ForegroundColor Red
        Write-Host "  处理: 确认代理已启动，然后给本仓库配置代理" -ForegroundColor Gray
        Write-Host "        git config http.proxy http://127.0.0.1:7897" -ForegroundColor Gray
        Write-Host "        git config https.proxy http://127.0.0.1:7897" -ForegroundColor Gray
    } elseif ($pushOut -match 'rejected|non-fast-forward|fetch first') {
        Write-Host "  原因: 远程有你本地没有的提交，推送被拒绝" -ForegroundColor Red
        Write-Host "  处理: 先同步再推（保留远程内容）" -ForegroundColor Gray
        Write-Host "        git pull --rebase $RemoteName $branch" -ForegroundColor Gray
        Write-Host "      或确认要覆盖远程（仓库是空的/只有自己的提交）再运行 push.cmd -Force" -ForegroundColor Gray
    } elseif ($pushOut -match 'Authentication failed|could not read Username|Permission denied|403') {
        Write-Host "  原因: 认证失败" -ForegroundColor Red
        Write-Host "  处理: 清掉旧的 GitHub 凭据后重试" -ForegroundColor Gray
        Write-Host "        cmdkey /delete:git:https://github.com" -ForegroundColor Gray
    } else {
        Write-Host "  原因未知，请查看上方 git 原始输出" -ForegroundColor Red
    }
    exit 1
}

# ============================================================
# 5. 结果
# ============================================================
Write-Section "完成"
$head2 = (Invoke-Git -ArgList @('log', '-1', '--format=%h %s') -Capture).Trim()
Write-Host "  [OK] 推送成功" -ForegroundColor Green
Write-Host "  最新提交: $head2" -ForegroundColor Green
Write-Host "  远程:     $remoteUrl" -ForegroundColor Gray
$track = (Invoke-Git -ArgList @('rev-parse', '--abbrev-ref', "$branch@{u}") -Capture).Trim()
if ($script:_gitExit -eq 0) {
    $pending = (Invoke-Git -ArgList @('rev-list', '--count', "@{u}..HEAD") -Capture).Trim()
    Write-Host "  跟踪分支: $track   未推送提交: $pending 条" -ForegroundColor Gray
}
Write-Host ""
Write-Host "  全部完成，祝你愉快 ✨" -ForegroundColor Cyan
