"""
系统优化执行引擎

把重装脚本 .bat / .ps1 的所有功能拆成可独立调用的步骤，
支持单个执行、批量执行、日志回调、参数化。

所有命令通过 subprocess 执行，不依赖 PowerShell 别名。
"""

import ctypes
import os
import re
import subprocess
import sys
from typing import Callable, Dict, List, Optional, Tuple


# -------------------------------------------------------------- 工具函数

def is_admin() -> bool:
    """是否以管理员权限运行（HKLM 操作和 sc config 需要）"""
    try:
        return ctypes.windll.shell32.IsUserAnAdmin() != 0
    except Exception:
        return False


def run_cmd(args: List[str], timeout: int = 60) -> Tuple[int, str, str]:
    """执行外部命令，返回 (exit_code, stdout, stderr)"""
    try:
        proc = subprocess.run(
            args,
            capture_output=True,
            text=True,
            encoding='gbk',
            errors='replace',
            timeout=timeout,
            creationflags=subprocess.CREATE_NO_WINDOW,
        )
        return proc.returncode, proc.stdout.strip(), proc.stderr.strip()
    except subprocess.TimeoutExpired:
        return -1, '', '命令超时'
    except FileNotFoundError:
        return -2, '', f'找不到可执行文件: {args[0]}'
    except Exception as exc:
        return -3, '', str(exc)


def run_powershell(script: str, timeout: int = 120) -> Tuple[int, str, str]:
    """运行一段 PowerShell 脚本"""
    ps = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'),
                      'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe')
    args = [ps, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', script]
    return run_cmd(args, timeout=timeout)


def reg_add(path: str, value_name: str, value_type: str, value_data: str) -> Tuple[int, str, str]:
    """reg add 的薄封装，遇到拒绝访问时自动回退到 PowerShell Set-ItemProperty"""
    args = ['reg', 'add', path, '/v', value_name, '/t', value_type, '/d', value_data, '/f']
    code, out, err = run_cmd(args)
    if code == 0:
        return code, out, err
    # reg add 可能因 ACL 保护返回 "拒绝访问"，尝试用 PowerShell 写入
    if '拒绝访问' in err or 'Access is denied' in err:
        ps_type_map = {'REG_DWORD': 'DWord', 'REG_SZ': 'String',
                       'REG_EXPAND_SZ': 'ExpandString', 'REG_BINARY': 'Binary',
                       'REG_QWORD': 'QWord', 'REG_MULTI_SZ': 'String[]'}
        ps_type = ps_type_map.get(value_type, 'String')
        hive_map = {'HKCU': 'HKCU:', 'HKLM': 'HKLM:', 'HKCR': 'HKCR:'}
        parts = path.split('\\', 1)
        if len(parts) == 2 and parts[0] in hive_map:
            ps_path = hive_map[parts[0]] + '\\' + parts[1]
            if ps_type == 'DWord':
                script = f"Set-ItemProperty -Path '{ps_path}' -Name '{value_name}' -Value {value_data} -Type DWord -Force -ErrorAction Stop"
            elif ps_type == 'QWord':
                script = f"Set-ItemProperty -Path '{ps_path}' -Name '{value_name}' -Value {value_data} -Type QWord -Force -ErrorAction Stop"
            else:
                script = f"Set-ItemProperty -Path '{ps_path}' -Name '{value_name}' -Value '{value_data}' -Type {ps_type} -Force -ErrorAction Stop"
            ps_code, ps_out, ps_err = run_powershell(script)
            if ps_code == 0:
                return 0, ps_out, ''
            return ps_code, ps_out, ps_err
    return code, out, err


def reg_query(path: str, value_name: str) -> Optional[str]:
    """查询注册表值，存在返回字符串值，不存在或出错返回 None"""
    args = ['reg', 'query', path, '/v', value_name]
    code, out, _ = run_cmd(args)
    if code != 0:
        return None
    # reg query 输出格式: HKEY_...\Path\n    ValueName    REG_xxx    data
    for line in out.splitlines():
        line = line.strip()
        if value_name in line and 'REG_' in line:
            parts = line.split(None, 2)  # value_name  REG_xxx  data
            if len(parts) >= 3:
                return parts[2].strip()
    return None


def reg_delete(path: str, value_name: str) -> Tuple[int, str, str]:
    args = ['reg', 'delete', path, '/v', value_name, '/f']
    return run_cmd(args)


def sc_control(service: str, action: str) -> Tuple[int, str, str]:
    """sc.exe start/stop/config"""
    args = ['sc', action, service]
    return run_cmd(args)


def sc_config(service: str, start_type: str) -> Tuple[int, str, str]:
    """sc.exe config <name> start= <type>"""
    args = ['sc', 'config', service, 'start=', start_type]
    return run_cmd(args)


def sc_query_start_type(service: str) -> Optional[str]:
    """查询服务的 START_TYPE（Auto start / Demand start / Disabled / ...），不存在返回 None"""
    code, out, _ = run_cmd(['sc', 'query', 'ex', service])
    if code != 0:
        return None
    for line in out.splitlines():
        line = line.strip()
        if line.startswith('START_TYPE') or line.startswith('START_TYPE    :') or line.startswith('        START_TYPE'):
            # 格式: START_TYPE    : 3  DEMAND_START
            parts = line.split(':', 1)
            if len(parts) > 1:
                return parts[1].strip()
    return None


def firewall_is_off() -> Optional[bool]:
    """查询防火墙是否所有配置文件都关闭，返回 True=全关 False=有开启 None=查询失败"""
    code, out, _ = run_cmd(['netsh', 'advfirewall', 'show', 'allprofiles', 'state'])
    if code != 0:
        return None
    has_on = False
    has_off = False
    for line in out.splitlines():
        line_lower = line.strip().lower()
        if 'on' in line_lower and 'state' not in line_lower.replace('state', ''):
            if re.search(r'\bON\b', line, re.IGNORECASE):
                has_on = True
        if re.search(r'\bOFF\b', line, re.IGNORECASE):
            has_off = True
    # 更直接：逐 profile 看 State 行
    states = re.findall(r'State\s*:\s*(\w+)', out, re.IGNORECASE)
    if not states:
        return None
    return all(s.lower() == 'off' for s in states)


# -------------------------------------------------------------- 日志回调

class Logger:
    """统一日志接口，GUI 层和静默层都可以复用"""

    def __init__(self, callback: Optional[Callable[[str, str], None]] = None):
        self._cb = callback or (lambda level, msg: None)

    def info(self, msg: str):
        self._cb('info', msg)

    def warn(self, msg: str):
        self._cb('warn', msg)

    def ok(self, msg: str):
        self._cb('ok', msg)

    def fail(self, msg: str):
        self._cb('fail', msg)


# -------------------------------------------------------------- 各步骤实现

def step_explorer(log: Logger) -> bool:
    """[1/10] 文件资源管理器设置"""
    path = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
    tweaks = [
        ('LaunchTo',       'REG_DWORD', '1'),     # Win+E 打开此电脑
        ('Hidden',         'REG_DWORD', '1'),     # 显示隐藏文件
    ]
    explorer_path = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer'
    tweaks2 = [
        ('link',           'REG_BINARY', '00000000'),   # 取消快捷方式后缀
    ]
    ok = True
    for name, t, d in tweaks:
        cur = reg_query(path, name)
        if cur == d:
            log.ok(f'  {name} = {d}（已是）')
            continue
        code, _, err = reg_add(path, name, t, d)
        log.ok(f'  {name} = {d}') if code == 0 else log.fail(f'  {name}: {err or f"exit {code}"}')
        ok &= (code == 0)
    for name, t, d in tweaks2:
        cur = reg_query(explorer_path, name)
        if cur == d:
            log.ok(f'  {name} = {d}（已是）')
            continue
        code, _, err = reg_add(explorer_path, name, t, d)
        log.ok(f'  {name} = {d}') if code == 0 else log.fail(f'  {name}: {err or f"exit {code}"}')
        ok &= (code == 0)
    return ok


def step_taskbar(log: Logger) -> bool:
    """[2/10] 任务栏设置"""
    adv = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
    tweaks = [
        ('TaskbarAl',                 'REG_DWORD', '1'),     # 居中对齐（Win11 默认）
        ('SearchboxTaskbarMode',      'REG_DWORD', '0'),     # 隐藏搜索框
        ('TaskbarDa',                 'REG_DWORD', '0'),     # 关闭小组件/天气
        ('TaskbarWidgets',            'REG_DWORD', '0'),
        ('TaskbarMn',                 'REG_DWORD', '0'),     # 关闭 Teams 聊天
        ('ShowTaskViewButton',        'REG_DWORD', '1'),     # 显示多任务/任务视图
        ('TaskbarSd',                 'REG_DWORD', '0'),     # 关闭触屏键盘
        ('ShowCopilotButton',         'REG_DWORD', '0'),     # 关闭 Copilot 按钮
        ('Start_TrackProgs',          'REG_DWORD', '0'),     # 关闭开始菜单推荐
        ('Start_ShowRecentDocs',      'REG_DWORD', '0'),
    ]
    feed = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Feeds'
    copilot_policy = r'HKCU\Software\Policies\Microsoft\Windows\WindowsCopilot'
    extra = [
        (feed, 'ShellFeedsTaskbarViewMode', 'REG_DWORD', '2'),
        (copilot_policy, 'AllowWindowsCopilot', 'REG_DWORD', '0'),
    ]
    # 新版 Win11 对这些注册表项有保护，失败时降级为 warn 不算整体失败
    protected = {'TaskbarDa', 'ShellFeedsTaskbarViewMode'}
    ok = True
    for name, t, d in tweaks:
        # 幂等性：已是目标值则跳过
        cur = reg_query(adv, name)
        if cur == d:
            log.ok(f'  {name} = {d}（已是）')
            continue
        code, _, err = reg_add(adv, name, t, d)
        if code == 0:
            log.ok(f'  {name} = {d}')
        elif name in protected:
            log.warn(f'  {name}: {err or "系统保护，跳过"}')
        else:
            log.fail(f'  {name}: {err or f"exit {code}"}')
            ok = False
    for p, n, t, d in extra:
        cur = reg_query(p, n)
        if cur == d:
            log.ok(f'  {n} = {d}（已是）')
            continue
        code, _, err = reg_add(p, n, t, d)
        if code == 0:
            log.ok(f'  {n} = {d}')
        elif n in protected:
            log.warn(f'  {n}: {err or "系统保护，跳过"}')
        else:
            log.fail(f'  {n}: {err or f"exit {code}"}')
            ok = False
    return ok


def step_privacy(log: Logger) -> bool:
    """[3/10] 隐私与广告"""
    adv = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
    tweaks = [
        (r'HKCU\Software\Microsoft\Windows\CurrentVersion\AdvertisingInfo', 'Enabled', '0'),
        (r'HKCU\Software\Microsoft\Windows\CurrentVersion\AdvertisingInfo', 'RegisteredByUser', '0'),
        (adv, 'ActivityHistoryEnabled', '0'),
        (r'HKCU\Software\Microsoft\Windows\CurrentVersion\Diagnostics', 'DiagnosticsLevel', '0'),
        (r'HKCU\Software\Microsoft\Input\Settings', 'IsExpansionEnabled', '0'),
    ]
    ok = True
    for p, n, d in tweaks:
        cur = reg_query(p, n)
        if cur == d:
            log.ok(f'  {n} = {d}（已是）')
            continue
        code, _, err = reg_add(p, n, 'REG_DWORD', d)
        log.ok(f'  {n} = {d}') if code == 0 else log.fail(f'  {n}: {err or f"exit {code}"}')
        ok &= (code == 0)

    # ContentDeliveryManager 一揽子广告开关
    cdm = r'HKCU\Software\Microsoft\Windows\CurrentVersion\ContentDeliveryManager'
    cdm_tweaks = {
        'SubscribedContent-338388Enabled': '0',
        'SubscribedContent-338389Enabled': '0',
        'SubscribedContent-310093Enabled': '0',
        'SubscribedContent-353698Enabled': '0',
        'SubscribedContent-353694Enabled': '0',
        'SystemSettingsSuggestionsEnabled': '0',
        'RotatingLockScreenEnabled': '0',
        'RotatingLockScreenOverlayEnabled': '0',
        'SoftLandingEnabled': '0',
        'SilentInstalledAppsEnabled': '0',
    }
    for n, d in cdm_tweaks.items():
        cur = reg_query(cdm, n)
        if cur == d:
            continue
        code, _, err = reg_add(cdm, n, 'REG_DWORD', d)
        log.ok(f'  ContentDeliveryManager.{n} = {d}') if code == 0 else log.fail(f'  {n}: {err or f"exit {code}"}')
        ok &= (code == 0)

    cur = reg_query(adv, 'ShowSyncProviderNotifications')
    if cur != '0':
        code, _, err = reg_add(adv, 'ShowSyncProviderNotifications', 'REG_DWORD', '0')
        log.ok(f'  ShowSyncProviderNotifications = 0') if code == 0 else log.fail(f'  ShowSyncProviderNotifications: {err}')
        ok &= (code == 0)

    # Search 路径 — Win11 新版有系统保护，失败降级为 warn
    search = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Search'
    search_protected = {'BingSearchEnabled', 'AllowSearchToUseCloud', 'AllowSearchToUseLocation'}
    for n in ('BingSearchEnabled', 'AllowSearchToUseCloud', 'AllowSearchToUseLocation'):
        cur = reg_query(search, n)
        if cur == '0':
            log.ok(f'  Search.{n} = 0（已是）')
            continue
        code, _, err = reg_add(search, n, 'REG_DWORD', '0')
        if code == 0:
            log.ok(f'  Search.{n} = 0')
        elif n in search_protected:
            log.warn(f'  Search.{n}: {err or "系统保护，跳过"}')
        else:
            log.fail(f'  {n}: {err or f"exit {code}"}')
            ok = False
    return ok


def step_performance(log: Logger) -> bool:
    """[4/10] 系统性能与服务，已达目标状态则跳过"""
    HIGH_PERF_GUID = '8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c'

    # 电源计划 — 先查当前激活方案
    code, out, err = run_cmd(['powercfg', '/getactivescheme'])
    if code == 0 and HIGH_PERF_GUID.lower() in out.lower():
        log.ok('  电源计划已是高性能，跳过')
    else:
        code2, _, _ = run_cmd(['powercfg', '/duplicatescheme', HIGH_PERF_GUID])
        code, out, err = run_cmd(['powercfg', '/setactive', HIGH_PERF_GUID])
        if code == 0:
            log.ok('  电源计划 → 高性能')
        else:
            log.warn(f'  切换高性能失败（可能系统不同）: {err or code}')

    # 关闭休眠 — powercfg /a 查询是否已关闭
    code, out, err = run_cmd(['powercfg', '/a'])
    if code == 0 and ('Hibernate' in out and 'not available' in out.lower()):
        log.ok('  休眠已关闭，跳过')
    else:
        code, out, err = run_cmd(['powercfg', '/hibernate', 'off'])
        log.ok('  休眠已关闭') if code == 0 else log.warn(f'  关闭休眠: {err or code}')

    # 禁用服务 — 先查 START_TYPE，已是 DISABLED 则跳过；服务不存在（1060）降级为 info
    for svc in ('SysMain', 'DiagTrack', 'dmwappushservice',
                'XblAuthManager', 'XblGameSave', 'XboxNetApiSvc'):
        start_type = sc_query_start_type(svc)
        if start_type is None:
            log.info(f'  服务 {svc} 不存在，跳过')
            continue
        if 'DISABLED' in start_type.upper():
            log.ok(f'  服务 {svc} 已是 disabled，跳过')
            continue
        sc_control(svc, 'stop')
        code, _, err = sc_config(svc, 'disabled')
        if code == 0:
            log.ok(f'  服务 {svc} → disabled')
        elif err and '1060' in err:
            log.info(f'  服务 {svc} 不存在，跳过')
        else:
            log.warn(f'  {svc}: {err or code}')

    # UWP 后台 — 幂等性检查
    cur = reg_query(r'HKCU\Software\Microsoft\Windows\CurrentVersion\BackgroundAccessApplications',
                    'GlobalUserDisabled')
    if cur == '1':
        log.ok('  UWP 后台限制已开启，跳过')
    else:
        code, _, err = reg_add(
            r'HKCU\Software\Microsoft\Windows\CurrentVersion\BackgroundAccessApplications',
            'GlobalUserDisabled', 'REG_DWORD', '1')
        log.ok('  限制 UWP 后台') if code == 0 else log.warn(f'  UWP 后台: {err}')

    # 游戏栏 / GameDVR
    for p, n, t, d in [
        (r'HKCU\Software\Microsoft\GameBar', 'UseNexusForGameBarEnabled', 'REG_DWORD', '0'),
        (r'HKCU\Software\Microsoft\GameBar', 'ShowStartupPanel', 'REG_DWORD', '0'),
        (r'HKCU\System\GameConfigStore', 'GameDVR_Enabled', 'REG_DWORD', '0'),
        (r'HKCU\Software\Microsoft\Windows\CurrentVersion\GameDVR', 'AppCaptureEnabled', 'REG_DWORD', '0'),
    ]:
        run_cmd(['reg', 'add', p, '/v', n, '/t', t, '/d', d, '/f'])

    # OneDrive 自启 — 若已为空则跳过
    cur_od = reg_query(r'HKCU\Software\Microsoft\Windows\CurrentVersion\Run', 'OneDrive')
    if cur_od and cur_od.strip():
        reg_add(r'HKCU\Software\Microsoft\Windows\CurrentVersion\Run', 'OneDrive', 'REG_SZ', '')
        run_cmd(['taskkill', '/f', '/im', 'OneDrive.exe'])
        log.ok('  OneDrive 自启已禁用')
    else:
        log.ok('  OneDrive 自启已禁用，跳过')

    # 窗口动画 — 幂等性
    cur_min = reg_query(r'HKCU\Control Panel\Desktop\WindowMetrics', 'MinAnimate')
    if cur_min != '1':
        reg_add(r'HKCU\Control Panel\Desktop\WindowMetrics', 'MinAnimate', 'REG_SZ', '1')
    cur_delay = reg_query(r'HKCU\Control Panel\Desktop', 'MenuShowDelay')
    if cur_delay != '400':
        reg_add(r'HKCU\Control Panel\Desktop', 'MenuShowDelay', 'REG_SZ', '400')

    return True


def step_no_reboot(log: Logger) -> bool:
    """[5/10] 关闭更新自动重启"""
    path = r'HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU'
    cur = reg_query(path, 'NoAutoRebootWithLoggedOnUsers')
    if cur == '1':
        log.ok('  已禁止更新自动重启（已是）')
        return True
    code, _, err = reg_add(path, 'NoAutoRebootWithLoggedOnUsers', 'REG_DWORD', '1')
    log.ok('  已禁止更新自动重启') if code == 0 else log.fail(f'  需要管理员权限: {err or code}')
    return code == 0


def step_firewall(log: Logger, enabled: bool = False) -> bool:
    """[6/10] 防火墙（默认关闭，高风险），已达目标状态则跳过"""
    state = 'on' if enabled else 'off'
    # 幂等性检查
    current = firewall_is_off()
    if current is not None:
        already_off = current
        if not enabled and already_off:
            log.ok('  防火墙已是关闭状态，跳过')
            return True
        if enabled and not already_off:
            # 全部开启判断
            pass  # 没有必要查"是否全开启"，直接往下执行
    code, _, err = run_cmd(['netsh', 'advfirewall', 'set', 'allprofiles', 'state', state])
    log.ok(f'  防火墙 → {"开启" if enabled else "关闭"}') if code == 0 else log.fail(f'  防火墙: {err or code}')
    return code == 0


def step_pagefile(log: Logger, drive: str = 'D', initial_mb: int = 4096, max_mb: int = 8192) -> bool:
    """[7/10] 页面文件迁移到指定盘符"""
    # 关闭自动管理
    code, _, err = reg_add(
        r'HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management',
        'AutomaticManagedPagefile', 'REG_DWORD', '0')
    if code != 0:
        log.fail(f'  关闭自动管理页面文件失败（需管理员）: {err or code}')
        return False

    script = (
        f"$drive = '{drive}'; "
        f"$init = {initial_mb}; $max = {max_mb}; "
        f"$pfPath = \"${{drive}}:\\pagefile.sys\"; "
        f"$pf = Get-CimInstance Win32_PageFileSetting -Filter \"Name='$pfPath'\" -ErrorAction SilentlyContinue; "
        f"if ($null -eq $pf) {{ "
        f"  New-CimInstance -ClassName Win32_PageFileSetting -Property @{{ Name=$pfPath; InitialSize=$init; MaximumSize=$max }} | Out-Null "
        f"}} else {{ "
        f"  Set-CimInstance -InputObject $pf -Property @{{ InitialSize=$init; MaximumSize=$max }} | Out-Null "
        f"}}; "
        f"Write-Host \"OK: $pfPath $init-$max MB\""
    )
    code, out, err = run_powershell(script)
    if code == 0 and 'OK:' in out:
        log.ok(f'  页面文件 → {drive}:\\pagefile.sys ({initial_mb}-{max_mb}MB)')
        log.warn('  提示：页面文件改动需重启生效')
        return True
    log.fail(f'  页面文件: {err or out or code}')
    return False


def step_defender(log: Logger) -> bool:
    """[8/10] 关闭 Windows Defender（高风险）"""
    policies = r'HKLM\SOFTWARE\Policies\Microsoft\Windows Defender'
    realtime = policies + r'\Real-Time Protection'
    tweaks = [
        (policies, 'DisableAntiSpyware', '1'),
        (policies, 'DisableAntiVirus', '1'),
        (policies, 'DisableRealtimeMonitoring', '1'),
        (policies, 'DisableSpecialRunningModes', '1'),
        (policies, 'DisableRoutinelyTakingAction', '1'),
        (realtime, 'DisableBehaviorMonitoring', '1'),
        (realtime, 'DisableOnAccessProtection', '1'),
        (realtime, 'DisableScanOnRealtimeEnable', '1'),
        (realtime, 'DisableRealtimeMonitoring', '1'),
    ]
    ok = True
    changed = False
    for p, n, d in tweaks:
        cur = reg_query(p, n)
        if cur == d:
            continue
        changed = True
        code, _, err = reg_add(p, n, 'REG_DWORD', d)
        ok &= (code == 0)
    if not changed:
        log.ok('  Defender 策略已写入（已是）')
    elif ok:
        log.ok('  Defender 策略已写入（防篡改开启时需手动关闭或重启进安全中心）')
    else:
        log.warn('  部分项写入失败（需管理员 / 防篡改开启）')
    return ok


# ------------------------------------------------------------------- 预装推广清单

# 每个条目：id（内部用）、中文名、Appx 包名正则、winget ID（可选）
BLOATWARE_CATALOG = [
    {'id': 'teams',      'name': 'Microsoft Teams',       'appx': r'Teams$|Teams\.',              'winget': 'MicrosoftTeams'},
    {'id': 'xbox_app',   'name': 'Xbox 应用',             'appx': r'XboxApp|Xbox\.App',           'winget': 'Microsoft.XboxApp'},
    {'id': 'xbox_game',  'name': 'Xbox 游戏吧',           'appx': r'XboxGaming|XboxIdentity',     'winget': 'Microsoft.XboxGamingOverlay'},
    {'id': 'candycrush', 'name': '糖果传奇 Candy Crush',  'appx': r'CandyCrush|CandySaga',        'winget': 'king.com.CandyCrushSaga'},
    {'id': 'solitaire',  'name': '微软纸牌 Solitaire',    'appx': r'Solitaire|MicrosoftSolitaire', 'winget': 'Microsoft.MicrosoftSolitaireCollection'},
    {'id': 'paint3d',    'name': '画图 3D Paint 3D',      'appx': r'Paint3D|MSPaint',             'winget': 'Microsoft.MSPaint'},
    {'id': 'clipchamp',  'name': 'Clipchamp 视频编辑器',  'appx': r'Clipchamp',                   'winget': 'Microsoft.Clipchamp'},
    {'id': 'outlook',    'name': 'Outlook 新版邮件',      'appx': r'OutlookForWindows',           'winget': 'Microsoft.OutlookForWindows'},
    {'id': 'mail',       'name': '旧版邮件与日历',        'appx': r'Communicationsapps|Calendar$|Mail$', 'winget': None},
    {'id': 'people',     'name': '人脉 People',           'appx': r'People$|MicrosoftPeople',      'winget': None},
    {'id': '3dbuilder',  'name': '3D 查看器 / 3D Builder','appx': r'3DBuilder|3DViewer',          'winget': None},
    {'id': 'spotify',    'name': 'Spotify',               'appx': r'Spotify',                     'winget': 'Spotify.Spotify'},
    {'id': 'tiktok',     'name': 'TikTok',                 'appx': r'TikTok',                      'winget': None},
    {'id': 'instagram',  'name': 'Instagram',             'appx': r'Instagram',                   'winget': None},
    {'id': 'facebook',   'name': 'Facebook',              'appx': r'Facebook',                    'winget': None},
    {'id': 'gethelp',    'name': '获取帮助 Get Help',     'appx': r'GetHelp|MicrosoftGetHelp',    'winget': None},
    {'id': 'getstarted', 'name': '入门提示 Get Started',  'appx': r'GetStarted|MicrosoftStarter', 'winget': None},
    {'id': 'officehub',  'name': 'Office Hub',            'appx': r'OfficeHub|MicrosoftOfficeHub','winget': None},
    {'id': 'groove',     'name': '旧版 Groove 音乐/电影', 'appx': r'ZuneMusic|ZuneVideo',         'winget': None},
    {'id': 'messaging',  'name': '旧版 Messaging 消息',   'appx': r'Messaging$',                  'winget': None},
]


def step_uninstall_bloat(log: Logger, selection: Optional[List[str]] = None) -> bool:
    """[9/10] 卸载预装推广应用

    Args:
        selection: 要卸载的条目标 id 列表（见 BLOATWARE_CATALOG）。
                   None 表示默认清理一揽子；空列表表示什么都不做。
    """
    if selection is not None and len(selection) == 0:
        log.info('  未选择任何预装应用，跳过')
        return True

    # 构造 Appx 正则
    selected = [s['id'] for s in BLOATWARE_CATALOG] if selection is None else selection
    selected_items = [item for item in BLOATWARE_CATALOG if item['id'] in selected]

    if not selected_items:
        log.info('  未匹配到任何预装应用，跳过')
        return True

    appx_patterns = [item['appx'] for item in selected_items if item['appx']]
    if appx_patterns:
        joined = '|'.join(appx_patterns)
        appx_script = (
            "$patterns = @(" + ','.join(f"'{p}'" for p in appx_patterns) + "); "
            "$pkgNames = Get-AppxPackage -AllUsers | Select-Object -ExpandProperty Name -Unique; "
            "$targets = $pkgNames | Where-Object { $pn = $_; $patterns | ForEach-Object { if ($pn -match $_) { $pn } } } | Select-Object -Unique; "
            "if ($targets) { "
            "$targets | ForEach-Object { Write-Host \"Appx: $_\"; Get-AppxPackage $_ -AllUsers | Remove-AppxPackage -ErrorAction SilentlyContinue } "
            "} else { Write-Host 'Appx: 未发现匹配项' }; "
            "Write-Host 'OK'"
        )
        code, out, err = run_powershell(appx_script, timeout=180)
        for line in out.splitlines():
            line = line.strip()
            if line and line != 'OK' and not line.startswith('Appx: 未发现'):
                log.ok(f'  {line}')
        if code == 0 and 'OK' in out:
            log.ok('  Appx 清理完成')
        else:
            log.warn(f'  Appx 部分失败: {err[:120] if err else code}')

    # winget 逐个试
    winget_ids = [item['winget'] for item in selected_items if item.get('winget')]
    for wid in winget_ids:
        r_code, _, r_err = run_cmd(['winget', 'uninstall', '--id', wid, '-e', '--silent'], timeout=60)
        if r_code == 0:
            log.ok(f'  winget 卸载 {wid}')
        elif r_err and 'not found' in r_err.lower():
            log.info(f'  winget {wid}: 未安装，跳过')
        else:
            log.warn(f'  winget {wid}: exit {r_code}')
    return True


def step_restart_explorer(log: Logger) -> bool:
    """[10/10] 重启资源管理器使设置生效"""
    run_cmd(['taskkill', '/f', '/im', 'explorer.exe'])
    import time
    time.sleep(1)
    code, _, err = run_cmd(['cmd', '/c', 'start', 'explorer.exe'])
    log.ok('  资源管理器已重启')
    return True


def step_migrate_user_dirs(log: Logger, target_root: str = r'D:\用户文件夹') -> bool:
    """迁移桌面/文档/下载到目标根目录（原脚本 4 独立脚本）"""
    import shutil

    sub_map = {
        'Desktop':     os.path.join(target_root, 'Desktop'),
        'Documents':   os.path.join(target_root, 'Documents'),
        'Downloads':   os.path.join(target_root, 'Downloads'),
    }
    src_map = {
        'Desktop':     os.path.join(os.environ['USERPROFILE'], 'Desktop'),
        'Documents':   os.path.join(os.environ['USERPROFILE'], 'Documents'),
        'Downloads':   os.path.join(os.environ['USERPROFILE'], 'Downloads'),
    }
    reg_map = {
        'Desktop':     (r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders',
                        'Desktop'),
        'Documents':   (r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders',
                        'Personal'),
        'Downloads':   (r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders',
                        '{374DE290-123F-4565-9164-39C4925E467B}'),
    }

    os.makedirs(target_root, exist_ok=True)
    for sub, dst in sub_map.items():
        os.makedirs(dst, exist_ok=True)
        log.info(f'  复制 {sub}: {src_map[sub]} → {dst}')
        # robocopy /E /XO /R:1 /W:1 —— 已存在文件不覆盖
        code, out, err = run_cmd([
            'robocopy', src_map[sub], dst,
            '/E', '/XO', '/R:1', '/W:1', '/NFL', '/NDL', '/NJH', '/NJS', '/NP'
        ], timeout=180)
        # robocopy 的退出码：0-7 都是正常
        if 0 <= code <= 7:
            log.ok(f'  {sub} 复制完成')
        else:
            log.fail(f'  {sub} robocopy 异常退出码 {code}: {err[:120] if err else out[:120]}')

    # 写注册表
    for sub, (path, name) in reg_map.items():
        code, _, err = reg_add(path, name, 'REG_EXPAND_SZ', sub_map[sub])
        log.ok(f'  注册表 {name} = {sub_map[sub]}') if code == 0 else log.fail(f'  {name}: {err or code}')

    # 重启资源管理器
    step_restart_explorer(log)
    log.warn('  原 C 盘文件保留未删除，请确认后手动清理')
    return True


def step_hide_extensions(log: Logger) -> bool:
    """隐藏已知文件类型的扩展名（Windows 默认行为）"""
    path = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
    cur = reg_query(path, 'HideFileExt')
    if cur == '1':
        log.ok('  HideFileExt = 1（隐藏扩展名，已是）')
        return True
    code, _, err = reg_add(path, 'HideFileExt', 'REG_DWORD', '1')
    if code == 0:
        log.ok('  HideFileExt = 1（隐藏扩展名）')
        return True
    log.fail(f'  写入失败: {err or code}')
    return False


def step_taskbar_always_combined(log: Logger) -> bool:
    """始终合并任务栏按钮"""
    path = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
    cur = reg_query(path, 'TaskbarGlomLevel')
    if cur == '0':
        log.ok('  TaskbarGlomLevel = 0（始终合并，已是）')
        return True
    # TaskbarGlomLevel: 0=始终合并, 1=空间不足时合并, 2=永不合并
    code, _, err = reg_add(path, 'TaskbarGlomLevel', 'REG_DWORD', '0')
    if code == 0:
        log.ok('  TaskbarGlomLevel = 0（始终合并任务栏按钮）')
        return True
    log.fail(f'  写入失败: {err or code}')
    return False


# -------------------------------------------------------------- 批量执行

# 每个可勾选的模块定义：id、标题、描述、需要管理员、执行函数、参数默认值
MODULE_DEFS: List[Dict] = [
    {
        'id': 'explorer', 'title': '文件资源管理器', 'desc': 'Win+E 打开此电脑 / 显示隐藏文件 / 取消快捷方式后缀',
        'admin_required': False, 'func': step_explorer,
    },
    {
        'id': 'taskbar', 'title': '任务栏与开始菜单', 'desc': '隐藏搜索 / 关闭小组件/Teams/Copilot/推荐',
        'admin_required': False, 'func': step_taskbar,
    },
    {
        'id': 'taskbar_always_combined', 'title': '始终合并任务栏', 'desc': '任务栏按钮始终合并，节省任务栏空间',
        'admin_required': False, 'func': step_taskbar_always_combined,
    },
    {
        'id': 'privacy', 'title': '隐私与广告', 'desc': '关闭广告 ID / 活动历史 / 诊断 / Bing 搜索 / OneDrive 广告',
        'admin_required': False, 'func': step_privacy,
    },
    {
        'id': 'performance', 'title': '性能与服务', 'desc': '高性能电源计划 / 关休眠 / 关 SysMain/DiagTrack/Xbox / 关 GameBar',
        'admin_required': True, 'func': step_performance,
    },
    {
        'id': 'no_reboot', 'title': '关闭更新自动重启', 'desc': 'Windows Update 有登录用户时不自动重启',
        'admin_required': True, 'func': step_no_reboot,
    },
    {
        'id': 'firewall', 'title': '防火墙', 'desc': '（高风险）一键关闭 Windows 防火墙',
        'admin_required': True, 'func': step_firewall, 'default_params': {'enabled': False},
    },
    {
        'id': 'pagefile', 'title': '虚拟内存到 D 盘', 'desc': '页面文件移到指定盘（默认 D，4096-8192MB）',
        'admin_required': True, 'func': step_pagefile,
        'default_params': {'drive': 'D', 'initial_mb': 4096, 'max_mb': 8192},
    },
    {
        'id': 'defender', 'title': '关闭 Defender', 'desc': '（高风险）写入策略关闭 Defender 实时防护',
        'admin_required': True, 'func': step_defender,
    },
    {
        'id': 'uninstall', 'title': '卸载预装推广应用',
        'desc': '清理 Appx 推广包 + winget 卸载，勾选右侧「配置」可自选',
        'admin_required': False, 'func': step_uninstall_bloat,
        'default_params': {'selection': None},  # None = 一揽子全清；[] = 跳过
        'configurable': True,
    },
    {
        'id': 'restart_explorer', 'title': '重启资源管理器', 'desc': '结束并重新启动 explorer.exe，使注册表改动立即生效',
        'admin_required': False, 'func': step_restart_explorer,
    },
    {
        'id': 'migrate_user_dirs', 'title': '迁移桌面/文档/下载', 'desc': '（原脚本 4）复制并改注册表到指定根目录（默认 D:\\用户文件夹）',
        'admin_required': False, 'func': step_migrate_user_dirs,
        'default_params': {'target_root': r'D:\用户文件夹'},
    },
    {
        'id': 'hide_extensions', 'title': '隐藏扩展名', 'desc': '（原脚本 3）隐藏已知文件类型的扩展名，Windows 默认行为',
        'admin_required': False, 'func': step_hide_extensions,
        'default_selected': True,
    },
]


def run_module(mod_id: str, logger: Logger, params: Optional[Dict] = None) -> bool:
    """执行单个模块"""
    mod = next((m for m in MODULE_DEFS if m['id'] == mod_id), None)
    if not mod:
        logger.fail(f'未知模块: {mod_id}')
        return False
    merged_params = {**(mod.get('default_params') or {}), **(params or {})}
    try:
        return bool(mod['func'](logger, **merged_params))
    except Exception as exc:
        logger.fail(f'模块异常: {exc}')
        return False


def run_modules(mod_ids: List[str], logger: Logger,
                param_overrides: Optional[Dict[str, Dict]] = None) -> Dict[str, bool]:
    """批量执行，返回每个模块的成功与否"""
    results: Dict[str, bool] = {}
    param_overrides = param_overrides or {}
    for mid in mod_ids:
        mod = next((m for m in MODULE_DEFS if m['id'] == mid), None)
        if mod is None:
            logger.fail(f'跳过未知模块 {mid}')
            continue
        logger.info(f'──▶ {mod["title"]}')
        results[mid] = run_module(mid, logger, param_overrides.get(mid))
    return results
