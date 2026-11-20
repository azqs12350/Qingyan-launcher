#Requires -Version 5.1
<#
  桌面性能监控悬浮窗（Windows 11，仅使用系统自带 .NET WinForms + WMI/CIM，无第三方依赖）
  - 右上角常驻置顶小窗：CPU / 内存 / 磁盘 / 网络 / GPU
  - 每 10 秒追加写入日志目录（默认本脚本所在目录的 logs 子目录）下 perf_yyyy-MM-dd.txt（UTF-8，含表头，可用 Excel 或脚本分析）
  - 窗口可拖动（按住任意位置拖），右上角 ✕ 关闭
  - GPU：优先读取真实硬件计数器；"驱动已装但读不到"与"未装驱动/无显卡"分开显示
  参数：-LogDir 可指定日志目录（默认 <脚本目录>\logs，不存在会自动创建）
#>
param(
    [string]$LogDir
)

$ErrorActionPreference = 'Continue'

# 日志目录跟随脚本位置，换盘符/换目录后无需修改
if (-not $LogDir) { $LogDir = Join-Path $PSScriptRoot 'logs' }

# 单实例：重复点击启动器时不再叠加第二个悬浮窗（进程退出时由系统自动释放）
$script:mutex = $null
try {
    $script:mutex = New-Object System.Threading.Mutex($false, 'Local\QingYan.Monitor.Overlay')
    if (-not $script:mutex.WaitOne(0)) { exit 0 }
} catch {}

# 未捕获异常写入 error.log，便于排查
trap {
    $line = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss') + '  ' + $_.Exception.ToString()
    try { Add-Content -LiteralPath (Join-Path $LogDir 'error.log') -Value $line -Encoding UTF8 } catch {}
    break
}

# ---------- 日志目录 ----------
if (-not (Test-Path -LiteralPath $LogDir)) {
    try { New-Item -ItemType Directory -Path $LogDir -Force -ErrorAction Stop | Out-Null } catch {}
}

# ---------- 运行状态（单线程：UI Timer tick 里直接采集，无跨线程） ----------
$script:m = @{
    Cpu            = $null
    MemUsedMB      = $null
    MemTotalMB     = $null
    MemPct         = $null
    DiskPct        = $null
    DiskReadMB     = $null
    DiskWriteMB    = $null
    NetDownBps     = $null
    NetUpBps       = $null
    GpuUtil        = $null
    GpuMemUsedMB   = $null
    LogOk          = $true
    LogText        = '等待首次记录'
    GpuState       = 'init'
    GpuTotalBytes  = 0.0
    GpuMsg         = '检测中…'
}

# ---------- 工具函数 ----------
function Format-Num($v, $fmt) {
    if ($null -eq $v) { return '' }
    return ([double]$v).ToString($fmt, [System.Globalization.CultureInfo]::InvariantCulture)
}

function Format-Rate([double]$bps) {
    if ($bps -ge 1MB) { return ('{0:N2} MB/s' -f ($bps / 1MB)) }
    if ($bps -ge 1KB) { return ('{0:N1} KB/s' -f ($bps / 1KB)) }
    return ('{0:N0} B/s' -f $bps)
}

# 采集异常：按来源限频写入 error.log（同一来源 5 分钟内只记一次），避免每 5 秒刷屏
$script:errLogAt = @{}
function Write-ErrorLog {
    param([string]$Source, [string]$Message)
    $now = Get-Date
    $last = $script:errLogAt[$Source]
    if ($null -ne $last -and ($now - $last).TotalSeconds -lt 300) { return }
    $script:errLogAt[$Source] = $now
    try { Add-Content -LiteralPath (Join-Path $LogDir 'error.log') -Value ($now.ToString('yyyy-MM-dd HH:mm:ss') + '  [' + $Source + '] ' + $Message) -Encoding UTF8 } catch {}
}

# ---------- GPU 能力探测（启动时执行一次） ----------
function Initialize-Gpu {
    try {
        $vcs = @(Get-CimInstance -ClassName Win32_VideoController -ErrorAction Stop)
        # 排除 Microsoft 基本显示适配器、远程/虚拟显示适配器，只认真实物理显卡
        $real = @($vcs | Where-Object { $_.Name -and $_.Name -notmatch 'Microsoft Basic|Todesk|Virtual|Remote|Mirror|Parsec|RDP' })
        if ($real.Count -eq 0) {
            $script:m.GpuState = 'nodriver'
            $script:m.GpuMsg = '不可用（未检测到显卡驱动）'
            return
        }

        # 显存总量：驱动注册表 qwMemorySize 优先（AdapterRAM 对大于 4GB 的卡会截断）
        $total = 0.0
        $base = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
        for ($i = 0; $i -le 15; $i++) {
            $keyPath = Join-Path $base ('{0:0000}' -f $i)
            try {
                $item = Get-ItemProperty -LiteralPath $keyPath -ErrorAction Stop
                $qw = $item.'HardwareInformation.qwMemorySize'
                if ($null -ne $qw -and [double]$qw -gt $total) { $total = [double]$qw }
            } catch {}
        }
        if ($total -le 0) {
            foreach ($vc in $real) {
                if ($vc.AdapterRAM -and [double]$vc.AdapterRAM -gt $total) { $total = [double]$vc.AdapterRAM }
            }
        }

        # 计数器可读性探测：驱动已装但计数器无效时，明确与"无显卡"区分
        $ok = $false
        try {
            $probe = @(Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -Filter "Name LIKE '%engtype_3D%'" -ErrorAction Stop)
            if ($probe.Count -gt 0) { $ok = $true }
        } catch {}

        if ($ok) {
            $script:m.GpuState = 'ok'
            $script:m.GpuTotalBytes = $total
        } else {
            $script:m.GpuState = 'readfail'
            $script:m.GpuMsg = '不可用（驱动已装，无计数器数据）'
        }
    } catch {
        $script:m.GpuState = 'nodriver'
        $script:m.GpuMsg = '不可用（GPU 信息读取失败）'
    }
}

# ---------- 原生 API：CPU / 内存走 kernel32，避免慢速 WMI ----------
if (-not ('NativePerf' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class NativePerf {
    [StructLayout(LayoutKind.Sequential)]
    public struct FILETIME { public uint Low; public uint High; }

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool GetSystemTimes(out FILETIME idle, out FILETIME kernel, out FILETIME user);

    [StructLayout(LayoutKind.Sequential)]
    public class MEMORYSTATUSEX {
        public uint dwLength;
        public uint dwMemoryLoad;
        public ulong ullTotalPhys;
        public ulong ullAvailPhys;
        public ulong ullTotalPageFile;
        public ulong ullAvailPageFile;
        public ulong ullTotalVirtual;
        public ulong ullAvailVirtual;
        public ulong ullAvailExtendedVirtual;
        public MEMORYSTATUSEX() { dwLength = (uint)Marshal.SizeOf(typeof(MEMORYSTATUSEX)); }
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool GlobalMemoryStatusEx([In, Out] MEMORYSTATUSEX lpBuffer);
}
'@
}

# CPU 占用：两次 GetSystemTimes 差值（单次约 0.02ms）
function Get-CpuPercent {
    try {
        $idle = New-Object NativePerf+FILETIME
        $kern = New-Object NativePerf+FILETIME
        $user = New-Object NativePerf+FILETIME
        if (-not [NativePerf]::GetSystemTimes([ref]$idle, [ref]$kern, [ref]$user)) { return $null }

        $i = ([uint64]$idle.High -shl 32) -bor [uint64]$idle.Low
        $k = ([uint64]$kern.High -shl 32) -bor [uint64]$kern.Low
        $u = ([uint64]$user.High -shl 32) -bor [uint64]$user.Low
        $total = $k + $u

        $result = $null
        if ($null -ne $script:prevCpuTotal -and $total -gt $script:prevCpuTotal) {
            $dTotal = [double]($total - $script:prevCpuTotal)
            $dIdle  = [double]($i - $script:prevCpuIdle)
            if ($dTotal -gt 0) {
                $busy = ($dTotal - $dIdle) / $dTotal * 100
                if ($busy -lt 0) { $busy = 0 }
                if ($busy -gt 100) { $busy = 100 }
                $result = [math]::Round($busy, 1)
            }
        }
        $script:prevCpuTotal = $total
        $script:prevCpuIdle = $i
        return $result
    } catch { Write-ErrorLog 'cpu' $_.Exception.Message; return $null }
}

# 内存：GlobalMemoryStatusEx（单次约 0.02ms）
function Get-MemInfo {
    try {
        $ms = New-Object NativePerf+MEMORYSTATUSEX
        if (-not [NativePerf]::GlobalMemoryStatusEx($ms)) { return $null }
        $totalMB = [double]$ms.ullTotalPhys / 1MB
        $freeMB  = [double]$ms.ullAvailPhys / 1MB
        if ($totalMB -le 0) { return $null }
        return @{
            Total = [math]::Round($totalMB, 1)
            Used  = [math]::Round($totalMB - $freeMB, 1)
            Pct   = [math]::Round(($totalMB - $freeMB) / $totalMB * 100, 1)
        }
    } catch { Write-ErrorLog 'memory' $_.Exception.Message; return $null }
}

# 磁盘：WMI 单次约 260ms，改为每 5 秒采一次（读到的就是这 5 秒的平均速率）
function Update-DiskMetrics {
    try {
        $d = Get-CimInstance -ClassName Win32_PerfFormattedData_PerfDisk_PhysicalDisk -Filter "Name='_Total'" -ErrorAction Stop
        $pct = [double]$d.PercentDiskTime
        if ($pct -lt 0) { $pct = 0 }
        if ($pct -gt 100) { $pct = 100 }
        $script:m.DiskPct = [math]::Round($pct, 0)
        $script:m.DiskReadMB = [math]::Round([double]$d.DiskReadBytesPersec / 1MB, 2)
        $script:m.DiskWriteMB = [math]::Round([double]$d.DiskWriteBytesPersec / 1MB, 2)
    } catch { $script:m.DiskPct = $null; Write-ErrorLog 'disk' $_.Exception.Message }
}

# 网络：缓存 NetworkInterface 对象（枚举约 40ms，只做一次；之后每次读取 <1ms）
function Initialize-Network {
    try {
        $script:nics = @([System.Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() |
            Where-Object { $_.OperationalStatus -eq 'Up' -and $_.NetworkInterfaceType -ne 'Loopback' })
    } catch { $script:nics = @() }
}

# ---------- 指标采集（每秒一次，稳态总耗时约 1ms） ----------
function Update-Metrics {
    param([switch]$SkipGpu, [switch]$SkipDisk)

    # CPU
    $script:m.Cpu = Get-CpuPercent

    # 内存
    $mem = Get-MemInfo
    if ($null -ne $mem) {
        $script:m.MemTotalMB = $mem.Total
        $script:m.MemUsedMB  = $mem.Used
        $script:m.MemPct     = $mem.Pct
    } else {
        $script:m.MemUsedMB = $null; $script:m.MemTotalMB = $null; $script:m.MemPct = $null
    }

    # 磁盘（较慢，调用方降频；跳过时沿用上次的值）
    if (-not $SkipDisk) { Update-DiskMetrics }

    # 网络：复用缓存对象，仅读累计字节做差分（每 60 秒刷新一次网卡列表）
    $script:m.NetDownBps = $null
    $script:m.NetUpBps = $null
    try {
        if ($null -eq $script:nics -or (($script:nicRefreshAge++) % 60) -eq 0) { Initialize-Network }
        if (@($script:nics).Count -gt 0) {
            $rx = 0.0; $tx = 0.0
            foreach ($n in $script:nics) {
                try {
                    $st = $n.GetIPStatistics()
                    $rx += [double]$st.BytesReceived
                    $tx += [double]$st.BytesSent
                } catch {}
            }
            $now = Get-Date
            if ($null -ne $script:netPrev) {
                $dt = ($now - $script:netPrev.Time).TotalSeconds
                if ($dt -gt 0.2) {
                    $script:m.NetDownBps = [math]::Max(0, ($rx - $script:netPrev.Rx) / $dt)
                    $script:m.NetUpBps = [math]::Max(0, ($tx - $script:netPrev.Tx) / $dt)
                }
            }
            $script:netPrev = @{ Rx = $rx; Tx = $tx; Time = $now }
        }
    } catch { Write-ErrorLog 'network' $_.Exception.Message }

    # GPU：仅当启动探测为 ok 时读取；读不到就留空，不造数（较慢，调用方降低频率）
    if (-not $SkipGpu -and $script:m.GpuState -eq 'ok') {
        try {
            $engines = @(Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -Filter "Name LIKE '%engtype_3D%'" -ErrorAction Stop)
            if ($engines.Count -gt 0) {
                # 同一物理引擎下按进程拆分，先按 (luid, eng) 求和，再取各引擎的最大值作为整体利用率
                $groups = @{}
                foreach ($eng in $engines) {
                    $key = $eng.Name
                    if ($eng.Name -match '^(?:pid_\d+_)?(luid_0x[0-9A-Fa-f]+_0x[0-9A-Fa-f]+_phys_\d+_eng_\d+)_engtype_3D') { $key = $Matches[1] }
                    if ($groups.ContainsKey($key)) { $groups[$key] = $groups[$key] + [double]$eng.UtilizationPercentage }
                    else { $groups[$key] = [double]$eng.UtilizationPercentage }
                }
                $max = 0.0
                foreach ($v in $groups.Values) { if ($v -gt $max) { $max = $v } }
                if ($max -gt 100) { $max = 100 }
                $script:m.GpuUtil = [math]::Round($max, 1)
            } else {
                $script:m.GpuUtil = $null
            }
        } catch {
            $script:m.GpuUtil = $null
            Write-ErrorLog 'gpu' $_.Exception.Message
        }

        try {
            $mems = @(Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUAdapterMemory -ErrorAction Stop)
            if ($mems.Count -gt 0) {
                $best = 0.0
                foreach ($mm in $mems) { if ([double]$mm.DedicatedUsage -gt $best) { $best = [double]$mm.DedicatedUsage } }
                $script:m.GpuMemUsedMB = [math]::Round($best / 1MB, 0)
            }
        } catch { Write-ErrorLog 'gpu-mem' $_.Exception.Message }
    }
}

# ---------- 日志文件（每 10 秒追加一行） ----------
function Write-LogRow {
    $now = Get-Date
    $path = Join-Path $LogDir ('perf_' + $now.ToString('yyyy-MM-dd') + '.txt')
    if (-not (Test-Path -LiteralPath $path)) {
        $header = 'Timestamp,CPU_Percent,Memory_Used_MB,Memory_Total_MB,Memory_Percent,Disk_Active_Percent,Disk_Read_MBps,Disk_Write_MBps,Net_Down_KBps,Net_Up_KBps,GPU_Status,GPU_Util_Percent,GPU_Mem_Used_MB,GPU_Mem_Total_MB'
        Set-Content -LiteralPath $path -Value $header -Encoding UTF8 -ErrorAction Stop
    }
    $netDown = $null
    if ($null -ne $script:m.NetDownBps) { $netDown = $script:m.NetDownBps / 1024 }
    $netUp = $null
    if ($null -ne $script:m.NetUpBps) { $netUp = $script:m.NetUpBps / 1024 }
    $gpuTotalMB = ''
    if ($script:m.GpuTotalBytes -gt 0) { $gpuTotalMB = Format-Num ($script:m.GpuTotalBytes / 1MB) '0' }

    $fields = @(
        $now.ToString('yyyy-MM-dd HH:mm:ss'),
        (Format-Num $script:m.Cpu '0.0'),
        (Format-Num $script:m.MemUsedMB '0.0'),
        (Format-Num $script:m.MemTotalMB '0.0'),
        (Format-Num $script:m.MemPct '0.0'),
        (Format-Num $script:m.DiskPct '0'),
        (Format-Num $script:m.DiskReadMB '0.00'),
        (Format-Num $script:m.DiskWriteMB '0.00'),
        (Format-Num $netDown '0.0'),
        (Format-Num $netUp '0.0'),
        $script:m.GpuState,
        (Format-Num $script:m.GpuUtil '0.0'),
        (Format-Num $script:m.GpuMemUsedMB '0'),
        $gpuTotalMB
    )
    Add-Content -LiteralPath $path -Value ($fields -join ',') -Encoding UTF8 -ErrorAction Stop
}

# ---------- 界面 ----------
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[void][System.Windows.Forms.Application]::EnableVisualStyles()

$colBg    = [System.Drawing.Color]::FromArgb(26, 29, 35)
$colText  = [System.Drawing.Color]::FromArgb(233, 236, 240)
$colDim   = [System.Drawing.Color]::FromArgb(148, 155, 166)
$colTrack = [System.Drawing.Color]::FromArgb(48, 53, 62)
$colLine  = [System.Drawing.Color]::FromArgb(44, 49, 58)
$colOk    = [System.Drawing.Color]::FromArgb(120, 175, 120)
$colErr   = [System.Drawing.Color]::FromArgb(235, 110, 90)

$script:fontTitle = New-Object System.Drawing.Font('Microsoft YaHei UI', 9.5, [System.Drawing.FontStyle]::Bold)
$script:fontRow   = New-Object System.Drawing.Font('Microsoft YaHei UI', 9)
$script:fontSmall = New-Object System.Drawing.Font('Microsoft YaHei UI', 8)

$form = New-Object System.Windows.Forms.Form
$form.Text = '性能监控'
$form.FormBorderStyle = [System.Windows.Forms.FormBorderStyle]::None
$form.TopMost = $true
$form.ShowInTaskbar = $false
$form.StartPosition = [System.Windows.Forms.FormStartPosition]::Manual
$form.AutoScaleMode = [System.Windows.Forms.AutoScaleMode]::None
$form.Size = New-Object System.Drawing.Size(296, 216)
$form.BackColor = $colBg

# 圆角（展开/收起切换后按新尺寸重建）
function Set-RoundRegion {
    param($target, [int]$radius)
    $d2 = $radius * 2
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddArc(0, 0, $d2, $d2, 180, 90)
    $p.AddArc(($target.Width - $d2), 0, $d2, $d2, 270, 90)
    $p.AddArc(($target.Width - $d2), ($target.Height - $d2), $d2, $d2, 0, 90)
    $p.AddArc(0, ($target.Height - $d2), $d2, $d2, 90, 90)
    $p.CloseFigure()
    $oldRegion = $target.Region
    $target.Region = New-Object System.Drawing.Region($p)
    if ($null -ne $oldRegion) { $oldRegion.Dispose() }
    $p.Dispose()
}
Set-RoundRegion $form 10

# 展开 / 收起（紧凑）切换：296x216 <-> 296x62
$script:collapsed = $false
function Set-Collapsed {
    param([bool]$state)
    $script:collapsed = $state
    if ($state) { $form.Size = New-Object System.Drawing.Size(296, 62) }
    else { $form.Size = New-Object System.Drawing.Size(296, 216) }
    Set-RoundRegion $form 10
    $form.Invalidate()
}

# 右上角，留出一点边距
$wa = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$form.Location = New-Object System.Drawing.Point(($wa.Right - $form.Width - 12), ($wa.Top + 12))

# 双缓冲，避免重绘闪烁
try {
    $flags = [System.Reflection.BindingFlags]::NonPublic -bor [System.Reflection.BindingFlags]::Instance
    $pi = [System.Windows.Forms.Form].GetProperty('DoubleBuffered', $flags)
    $pi.SetValue($form, $true, $null)
} catch {}

$form.Add_Paint({
    param($sender, $e)
    $g = $e.Graphics
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::ClearTypeGridFit
    $w = [single]$sender.ClientSize.Width

    $sfL = New-Object System.Drawing.StringFormat
    $sfL.Alignment = [System.Drawing.StringAlignment]::Near
    $sfL.LineAlignment = [System.Drawing.StringAlignment]::Center
    $sfR = New-Object System.Drawing.StringFormat
    $sfR.Alignment = [System.Drawing.StringAlignment]::Far
    $sfR.LineAlignment = [System.Drawing.StringAlignment]::Center

    $bText  = New-Object System.Drawing.SolidBrush($colText)
    $bDim   = New-Object System.Drawing.SolidBrush($colDim)
    $bTrack = New-Object System.Drawing.SolidBrush($colTrack)

    $g.DrawString('性能监控', $script:fontTitle, $bText, (New-Object System.Drawing.RectangleF(6, 3, ($w - 96), 22)), $sfL)

    $sfC = New-Object System.Drawing.StringFormat
    $sfC.Alignment = [System.Drawing.StringAlignment]::Center
    $sfC.LineAlignment = [System.Drawing.StringAlignment]::Center
    $toggleGlyph = '+'
    if (-not $script:collapsed) { $toggleGlyph = '−' }
    $g.DrawString($toggleGlyph, $script:fontTitle, $bDim, (New-Object System.Drawing.RectangleF(($w - 74), 4, 36, 20)), $sfC)
    $g.DrawString('✕', $script:fontTitle, $bDim, (New-Object System.Drawing.RectangleF(($w - 38), 4, 38, 20)), $sfC)

    $pen = New-Object System.Drawing.Pen($colLine, 1)
    $g.DrawLine($pen, [single]6, [single]28, ($w - 6), [single]28)
    $pen.Dispose()

    # 紧凑态：只显示一行关键指标
    if ($script:collapsed) {
        $pCpu = '—'
        if ($null -ne $script:m.Cpu) { $pCpu = '{0:N0}%' -f $script:m.Cpu }
        $pMem = '—'
        if ($null -ne $script:m.MemPct) { $pMem = '{0:N0}%' -f $script:m.MemPct }
        $pDisk = '—'
        if ($null -ne $script:m.DiskPct) { $pDisk = '{0:N0}%' -f $script:m.DiskPct }
        $pGpu = '—'
        if ($script:m.GpuState -eq 'ok' -and $null -ne $script:m.GpuUtil) { $pGpu = '{0:N0}%' -f $script:m.GpuUtil }
        elseif ($script:m.GpuState -ne 'init') { $pGpu = '不可用' }
        $summary = 'CPU ' + $pCpu + '  内存 ' + $pMem + '  磁盘 ' + $pDisk + '  GPU ' + $pGpu
        $g.DrawString($summary, $script:fontRow, $bText, (New-Object System.Drawing.RectangleF(6, 31, ($w - 12), 22)), $sfL)
        $bText.Dispose(); $bDim.Dispose(); $bTrack.Dispose()
        $sfL.Dispose(); $sfR.Dispose(); $sfC.Dispose()
        return
    }

    $cpuText = '—'
    if ($null -ne $script:m.Cpu) { $cpuText = '{0:N1}%' -f $script:m.Cpu }

    $memText = '—'
    if ($null -ne $script:m.MemUsedMB) {
        $memText = '{0:N1} / {1:N1} GB   {2:N0}%' -f ($script:m.MemUsedMB / 1024), ($script:m.MemTotalMB / 1024), $script:m.MemPct
    }

    $diskText = '—'
    if ($null -ne $script:m.DiskPct) {
        $diskText = '{0:N0}%   读 {1:N2}   写 {2:N2} MB/s' -f $script:m.DiskPct, $script:m.DiskReadMB, $script:m.DiskWriteMB
    }

    $netText = '—'
    if ($null -ne $script:m.NetDownBps) {
        $netText = '↓ ' + (Format-Rate $script:m.NetDownBps) + '   ↑ ' + (Format-Rate $script:m.NetUpBps)
    }

    $gpuText = $script:m.GpuMsg
    $gpuPct = $null
    if ($script:m.GpuState -eq 'ok') {
        $gpuText = '—'
        if ($null -ne $script:m.GpuUtil) {
            $gpuText = '{0:N0}%' -f $script:m.GpuUtil
            if ($null -ne $script:m.GpuMemUsedMB) {
                if ($script:m.GpuTotalBytes -gt 0) {
                    $gpuText = $gpuText + ('   显存 {0:N2}/{1:N1} GB' -f ($script:m.GpuMemUsedMB / 1024), ($script:m.GpuTotalBytes / 1GB))
                } else {
                    $gpuText = $gpuText + ('   显存 {0:N2} GB' -f ($script:m.GpuMemUsedMB / 1024))
                }
            }
        }
        $gpuPct = $script:m.GpuUtil
    }

    $rows = @(
        @{ L = 'CPU';  V = $cpuText;  P = $script:m.Cpu;     C = [System.Drawing.Color]::FromArgb(79, 195, 247) },
        @{ L = '内存'; V = $memText;  P = $script:m.MemPct;  C = [System.Drawing.Color]::FromArgb(102, 187, 106) },
        @{ L = '磁盘'; V = $diskText; P = $script:m.DiskPct; C = [System.Drawing.Color]::FromArgb(255, 167, 38) },
        @{ L = '网络'; V = $netText;  P = $null;             C = [System.Drawing.Color]::Transparent },
        @{ L = 'GPU';  V = $gpuText;  P = $gpuPct;           C = [System.Drawing.Color]::FromArgb(239, 83, 80) }
    )

    $y = [single]33
    foreach ($r in $rows) {
        $g.DrawString($r.L, $script:fontRow, $bDim, (New-Object System.Drawing.RectangleF(6, $y, 46, 18)), $sfL)
        $g.DrawString($r.V, $script:fontRow, $bText, (New-Object System.Drawing.RectangleF(56, $y, ($w - 62), 18)), $sfR)
        if ($null -ne $r.P) {
            $pct = [double]$r.P
            if ($pct -lt 0) { $pct = 0 }
            if ($pct -gt 100) { $pct = 100 }
            $g.FillRectangle($bTrack, [single]6, ($y + 20), ($w - 12), [single]3)
            $bw = ($w - 12) * $pct / 100
            if ($bw -ge 0.6) {
                $b = New-Object System.Drawing.SolidBrush($r.C)
                $g.FillRectangle($b, [single]6, ($y + 20), [single]$bw, [single]3)
                $b.Dispose()
            }
        }
        $y += 31
    }

    $logColor = $colOk
    if (-not $script:m.LogOk) { $logColor = $colErr }
    $bLog = New-Object System.Drawing.SolidBrush($logColor)
    $g.DrawString($script:m.LogText, $script:fontSmall, $bLog, (New-Object System.Drawing.RectangleF(6, 193, ($w - 12), 16)), $sfL)

    $bText.Dispose(); $bDim.Dispose(); $bTrack.Dispose(); $bLog.Dispose()
    $sfL.Dispose(); $sfR.Dispose(); $sfC.Dispose()
})

# 拖动 / 关闭
$script:dragging = $false
$script:resumeAt = [DateTime]::MinValue
$script:dragOffX = 0
$script:dragOffY = 0

$form.Add_MouseDown({
    param($sender, $e)
    if ($e.Button -ne [System.Windows.Forms.MouseButtons]::Left) { return }
    $cw = $sender.ClientSize.Width
    # 关闭按钮：右上角 38x30 区域
    if ($e.X -ge ($cw - 38) -and $e.Y -le 30) {
        $sender.Close()
        return
    }
    # 展开/收起按钮：关闭按钮左侧 36x30 区域（与拖动互斥，命中后不进入拖动）
    if ($e.X -ge ($cw - 74) -and $e.Y -le 30) {
        Set-Collapsed (-not $script:collapsed)
        return
    }
    $script:dragging = $true
    $script:resumeAt = [DateTime]::MaxValue  # 拖动期间暂停采集
    $sender.Capture = $true
    $p = [System.Windows.Forms.Cursor]::Position
    $script:dragOffX = $p.X - $sender.Left
    $script:dragOffY = $p.Y - $sender.Top
})

$form.Add_MouseMove({
    param($sender, $e)
    if (-not $script:dragging) { return }
    $p = [System.Windows.Forms.Cursor]::Position
    $sender.Location = New-Object System.Drawing.Point(($p.X - $script:dragOffX), ($p.Y - $script:dragOffY))
})

$form.Add_MouseUp({
    param($sender, $e)
    $script:dragging = $false
    $script:resumeAt = (Get-Date).AddMilliseconds(300)  # 松手后再缓 300ms 恢复采集
    $sender.Capture = $false
})

# ---------- 初始化采集器（一次性开销集中在启动阶段） ----------
$script:netPrev = $null
$script:nics = $null
$script:nicRefreshAge = 0
$script:prevCpuIdle = $null
$script:prevCpuTotal = $null
$script:tickCount = 0

Initialize-Gpu
Initialize-Network
Update-DiskMetrics                         # 首次磁盘采样，避免前 5 秒显示为空
$null = Get-CpuPercent                    # 预热 CPU 差值基线
$script:lastLog = $null

$script:timer = New-Object System.Windows.Forms.Timer
$script:timer.Interval = 1000
$script:timer.Add_Tick({
    # 拖动窗口（以及松手后 300ms）不采集：WMI 查询会阻塞 UI 线程，导致拖动卡顿
    if ($script:dragging -or (Get-Date) -lt $script:resumeAt) { return }

    try {
        $script:tickCount++
        # 磁盘与 GPU 走 WMI，单次各约 300ms：降到每 5 秒一次，且互相错开，避免同一秒内叠加
        $skipDisk = ($script:tickCount % 5) -ne 0
        $skipGpu  = ($script:tickCount % 5) -ne 2
        Update-Metrics -SkipGpu:$skipGpu -SkipDisk:$skipDisk
        $now = Get-Date
        if ($null -eq $script:lastLog -or ($now - $script:lastLog).TotalSeconds -ge 10) {
            try {
                Write-LogRow
                $script:lastLog = $now
                $script:m.LogOk = $true
                $script:m.LogText = '日志已写入 ' + $now.ToString('HH:mm:ss') + ' · 每 10 秒追加'
            } catch {
                $script:m.LogOk = $false
                $script:m.LogText = '日志写入失败：' + $_.Exception.Message
            }
        }
    } catch { Write-ErrorLog 'tick' $_.Exception.Message }
    $form.Invalidate()
})
$script:timer.Start()

try {
    [void][System.Windows.Forms.Application]::Run($form)
} finally {
    $script:timer.Stop()
    $script:timer.Dispose()
}
