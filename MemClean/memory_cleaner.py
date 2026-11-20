"""
内存清理引擎

只做三类可安全执行的释放动作：
  1. 修剪各进程工作集（EmptyWorkingSet）：让进程把闲置物理页交还给系统
  2. 清空系统工作集 / 刷新已修改页面 / 释放待机列表（NtSetSystemInformation）
  3. 清空系统文件缓存（SetSystemFileCacheSize）

明确不做：不结束任何进程、不改页文件配置、不改任何系统设置。
每一步都会返回明确的结果与原因，失败/跳过不会被吞掉。
"""

import ctypes
import os
import time
from ctypes import wintypes

kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
psapi = ctypes.WinDLL('psapi', use_last_error=True)
ntdll = ctypes.WinDLL('ntdll', use_last_error=True)
advapi32 = ctypes.WinDLL('advapi32', use_last_error=True)
shell32 = ctypes.WinDLL('shell32', use_last_error=True)

# ---------------------------------------------------------------- 常量

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_SET_QUOTA = 0x0100

TOKEN_ADJUST_PRIVILEGES = 0x0020
TOKEN_QUERY = 0x0008
SE_PRIVILEGE_ENABLED = 0x0002
ERROR_NOT_ALL_ASSIGNED = 1300

SYSTEM_MEMORY_LIST_INFORMATION = 80
MEMORY_EMPTY_WORKING_SETS = 2
MEMORY_FLUSH_MODIFIED_LIST = 3
MEMORY_PURGE_STANDBY_LIST = 4

# ---------------------------------------------------------------- Win32 结构


class MEMORYSTATUSEX(ctypes.Structure):
    _fields_ = [
        ('dwLength', wintypes.DWORD),
        ('dwMemoryLoad', wintypes.DWORD),
        ('ullTotalPhys', ctypes.c_ulonglong),
        ('ullAvailPhys', ctypes.c_ulonglong),
        ('ullTotalPageFile', ctypes.c_ulonglong),
        ('ullAvailPageFile', ctypes.c_ulonglong),
        ('ullTotalVirtual', ctypes.c_ulonglong),
        ('ullAvailVirtual', ctypes.c_ulonglong),
        ('ullAvailExtendedVirtual', ctypes.c_ulonglong),
    ]


class LUID(ctypes.Structure):
    _fields_ = [('LowPart', wintypes.DWORD), ('HighPart', wintypes.LONG)]


class LUID_AND_ATTRIBUTES(ctypes.Structure):
    _fields_ = [('Luid', LUID), ('Attributes', wintypes.DWORD)]


class TOKEN_PRIVILEGES(ctypes.Structure):
    _fields_ = [('PrivilegeCount', wintypes.DWORD), ('Privileges', LUID_AND_ATTRIBUTES * 1)]


# 显式声明参数/返回类型，避免 64 位句柄被截断
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.restype = wintypes.BOOL
kernel32.GetCurrentProcess.restype = wintypes.HANDLE
kernel32.GlobalMemoryStatusEx.argtypes = [ctypes.POINTER(MEMORYSTATUSEX)]
kernel32.GlobalMemoryStatusEx.restype = wintypes.BOOL
kernel32.SetSystemFileCacheSize.argtypes = [ctypes.c_size_t, ctypes.c_size_t, wintypes.DWORD]
kernel32.SetSystemFileCacheSize.restype = wintypes.BOOL

psapi.EnumProcesses.argtypes = [ctypes.POINTER(wintypes.DWORD), wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
psapi.EnumProcesses.restype = wintypes.BOOL
psapi.EmptyWorkingSet.argtypes = [wintypes.HANDLE]
psapi.EmptyWorkingSet.restype = wintypes.BOOL

ntdll.NtSetSystemInformation.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.c_ulong]
ntdll.NtSetSystemInformation.restype = ctypes.c_long

advapi32.OpenProcessToken.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)]
advapi32.OpenProcessToken.restype = wintypes.BOOL
advapi32.LookupPrivilegeValueW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.POINTER(LUID)]
advapi32.LookupPrivilegeValueW.restype = wintypes.BOOL
advapi32.AdjustTokenPrivileges.argtypes = [
    wintypes.HANDLE,
    wintypes.BOOL,
    ctypes.POINTER(TOKEN_PRIVILEGES),
    wintypes.DWORD,
    ctypes.c_void_p,
    ctypes.c_void_p,
]
advapi32.AdjustTokenPrivileges.restype = wintypes.BOOL

# ---------------------------------------------------------------- 基础能力


def is_admin():
    """当前进程是否已提权"""
    try:
        return bool(shell32.IsUserAnAdmin())
    except Exception:
        return False


def memory_status():
    """返回 {total, available, load}，单位字节 / 百分比"""
    status = MEMORYSTATUSEX()
    status.dwLength = ctypes.sizeof(MEMORYSTATUSEX)
    if not kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        raise OSError(ctypes.get_last_error(), 'GlobalMemoryStatusEx 调用失败')
    return {
        'total': int(status.ullTotalPhys),
        'available': int(status.ullAvailPhys),
        'load': int(status.dwMemoryLoad),
    }


def _enable_privilege(name):
    """在自身令牌里启用一个特权；本来就是管理员才可能成功"""
    token = wintypes.HANDLE()
    if not advapi32.OpenProcessToken(
        kernel32.GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, ctypes.byref(token)
    ):
        return False
    try:
        luid = LUID()
        if not advapi32.LookupPrivilegeValueW(None, name, ctypes.byref(luid)):
            return False
        privileges = TOKEN_PRIVILEGES()
        privileges.PrivilegeCount = 1
        privileges.Privileges[0].Luid = luid
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED
        ctypes.set_last_error(0)
        if not advapi32.AdjustTokenPrivileges(token, False, ctypes.byref(privileges), 0, None, None):
            return False
        # 令牌没持有该特权时调用会"成功"但 last_error 是 ERROR_NOT_ALL_ASSIGNED
        return ctypes.get_last_error() != ERROR_NOT_ALL_ASSIGNED
    finally:
        kernel32.CloseHandle(token)


def _format_ntstatus(status):
    return '0x%08X' % (status & 0xFFFFFFFF)


def _set_memory_list(command, privilege='SeProfileSingleProcessPrivilege'):
    """调用 NtSetSystemInformation 执行系统内存列表操作"""
    if not _enable_privilege(privilege):
        return False, '未能启用特权 %s' % privilege
    value = ctypes.c_int(command)
    status = ntdll.NtSetSystemInformation(
        SYSTEM_MEMORY_LIST_INFORMATION, ctypes.byref(value), ctypes.sizeof(value)
    )
    if status == 0:
        return True, ''
    if status & 0xFFFFFFFF == 0xC0000022:
        return False, '系统拒绝访问（需要管理员权限）'
    return False, 'NTSTATUS %s' % _format_ntstatus(status)


def _enumerate_pids():
    count = 2048
    while count <= 65536:
        buffer = (wintypes.DWORD * count)()
        needed = wintypes.DWORD()
        if not psapi.EnumProcesses(buffer, ctypes.sizeof(buffer), ctypes.byref(needed)):
            raise OSError(ctypes.get_last_error(), 'EnumProcesses 调用失败')
        used = needed.value // ctypes.sizeof(wintypes.DWORD)
        if used < count:
            return list(buffer[:used])
        count *= 2
    return list(buffer[: needed.value // ctypes.sizeof(wintypes.DWORD)])


# ---------------------------------------------------------------- 清理动作


def trim_process_working_sets():
    """修剪所有可访问进程的工作集（不结束进程，只让它交还闲置内存）"""
    own_pid = os.getpid()
    trimmed = 0
    skipped = 0
    failed = 0

    for pid in _enumerate_pids():
        if pid in (0, 4, own_pid):
            continue
        handle = kernel32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_SET_QUOTA, False, pid)
        if not handle:
            # 受保护进程 / 其他用户进程 / 已退出进程，都归入跳过
            skipped += 1
            continue
        try:
            if psapi.EmptyWorkingSet(handle):
                trimmed += 1
            else:
                failed += 1
        finally:
            kernel32.CloseHandle(handle)

    if trimmed == 0:
        return 'failed', '没有可修剪的进程（跳过 %d 个受保护进程）' % skipped

    message = '已修剪 %d 个进程，跳过 %d 个受保护进程' % (trimmed, skipped)
    if failed:
        message += '，%d 个失败' % failed
    if not is_admin():
        message += '（系统进程需管理员）'
    return ('done' if failed == 0 else 'partial'), message


def empty_system_working_sets():
    ok, error = _set_memory_list(MEMORY_EMPTY_WORKING_SETS)
    return ('done', '已清空系统工作集') if ok else ('failed', error)


def clear_file_cache():
    """清空系统文件缓存工作集；需要 SeIncreaseQuotaPrivilege"""
    if not _enable_privilege('SeIncreaseQuotaPrivilege'):
        return 'failed', '未能启用 SeIncreaseQuotaPrivilege（需要管理员权限）'
    # SIZE_T(-1) 表示按系统策略清空缓存工作集
    if kernel32.SetSystemFileCacheSize(ctypes.c_size_t(-1), ctypes.c_size_t(-1), 0):
        return 'done', '已清空系统文件缓存'
    error = ctypes.get_last_error()
    if error == 5:  # ERROR_ACCESS_DENIED
        return 'failed', '系统拒绝访问（需要管理员权限）'
    return 'failed', 'SetSystemFileCacheSize 失败，错误码 %d' % error


def flush_modified_page_list():
    ok, error = _set_memory_list(MEMORY_FLUSH_MODIFIED_LIST)
    return ('done', '已刷新已修改页面列表') if ok else ('failed', error)


def purge_standby_list():
    ok, error = _set_memory_list(MEMORY_PURGE_STANDBY_LIST)
    return ('done', '已释放待机内存列表') if ok else ('failed', error)


# ---------------------------------------------------------------- 步骤定义

STEPS = [
    {
        'key': 'trim',
        'title': '修剪进程工作集',
        'hint': '让各进程交还闲置物理内存，不影响运行',
        'requires_admin': False,
        'deep_only': False,
        'run': trim_process_working_sets,
    },
    {
        'key': 'system-working-set',
        'title': '清空系统工作集',
        'hint': '回收系统缓存占用的工作集内存',
        'requires_admin': True,
        'deep_only': True,
        'run': empty_system_working_sets,
    },
    {
        'key': 'file-cache',
        'title': '清空系统文件缓存',
        'hint': '按系统策略回收文件缓存，读写过的文件仍在磁盘上',
        'requires_admin': True,
        'deep_only': True,
        'run': clear_file_cache,
    },
    {
        'key': 'modified-pages',
        'title': '刷新已修改页面列表',
        'hint': '把已修改页面写回磁盘，释放这部分物理内存',
        'requires_admin': True,
        'deep_only': True,
        'run': flush_modified_page_list,
    },
    {
        'key': 'standby-list',
        'title': '释放待机内存列表',
        'hint': '回收处于待机状态的缓存页',
        'requires_admin': True,
        'deep_only': True,
        'run': purge_standby_list,
    },
]


def run_cleanup(on_step_start=None, on_step_result=None, depth='light'):
    """
    执行一次完整清理。

    depth='light' 只修剪进程工作集；depth='deep' 额外执行四项系统级清理。
    on_step_start(index)              某一步开始
    on_step_result(index, status, msg) 某一步结束，status ∈ done/partial/excluded/skipped/failed
    """
    deep = depth == 'deep'
    admin = is_admin()
    before = memory_status()['available']
    started = time.perf_counter()
    items = []

    for index, step in enumerate(STEPS):
        if on_step_start:
            on_step_start(index)

        if step['deep_only'] and not deep:
            status, message = 'excluded', '轻度清理不执行此项，切换深度清理才会执行'
        elif step['requires_admin'] and not admin:
            status, message = 'skipped', '需要管理员权限，本次已跳过'
        else:
            try:
                status, message = step['run']()
            except Exception as exc:  # 单步异常不影响后续步骤
                status, message = 'failed', '%s: %s' % (type(exc).__name__, exc)

        item = {
            'key': step['key'],
            'title': step['title'],
            'status': status,
            'message': message,
            'requires_admin': step['requires_admin'],
        }
        items.append(item)
        if on_step_result:
            on_step_result(index, status, message)

        # 让界面能看清每一步的切换，也给系统一点回收时间；未启用项无需等待
        if status != 'excluded':
            time.sleep(0.18)

    # 释放动作由系统异步完成，稍等一下再取可用内存
    time.sleep(0.9)
    after_status = memory_status()

    counts = {'done': 0, 'partial': 0, 'excluded': 0, 'skipped': 0, 'failed': 0}
    for item in items:
        counts[item['status']] = counts.get(item['status'], 0) + 1

    return {
        'depth': 'deep' if deep else 'light',
        'admin': admin,
        'before': before,
        'after': after_status['available'],
        'delta': after_status['available'] - before,
        'total': after_status['total'],
        'load': after_status['load'],
        'elapsed': time.perf_counter() - started,
        'counts': counts,
        'items': items,
    }
