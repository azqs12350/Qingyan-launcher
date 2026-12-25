// 内存清理引擎：只做三类可安全执行的释放动作。
//   1. 修剪各进程工作集（EmptyWorkingSet）
//   2. 清空系统工作集 / 刷新已修改页面 / 释放待机列表（NtSetSystemInformation）
//   3. 清空系统文件缓存（SetSystemFileCacheSize）
// 不结束任何进程、不改页文件配置、不改系统设置；每一步都回报明确的结果与原因。
#include "memclean.h"

#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include "util.h"

#pragma GCC diagnostic ignored "-Wcast-function-type"

namespace mc {

namespace {

// 与 PROCESS_MEMORY_COUNTERS 同布局；本机用 psapi.dll 动态解析，不依赖 psapi.h 与 -lpsapi
struct ProcessMemoryCounters {
  DWORD cb;
  DWORD PageFaultCount;
  SIZE_T PeakWorkingSetSize;
  SIZE_T WorkingSetSize;
  SIZE_T QuotaPeakPagedPoolUsage;
  SIZE_T QuotaPagedPoolUsage;
  SIZE_T QuotaPeakNonPagedPoolUsage;
  SIZE_T QuotaNonPagedPoolUsage;
  SIZE_T PagefileUsage;
  SIZE_T PeakPagefileUsage;
};

// 与 PERFORMANCE_INFORMATION 同布局，只用来读 SystemCache（真实缓存占用）
struct PerformanceInfo {
  DWORD cb;
  SIZE_T CommitTotal;
  SIZE_T CommitLimit;
  SIZE_T CommitPeak;
  SIZE_T PhysicalTotal;
  SIZE_T PhysicalAvailable;
  SIZE_T SystemCache;
  SIZE_T KernelTotal;
  SIZE_T KernelPaged;
  SIZE_T KernelNonpaged;
  SIZE_T PageSize;
  DWORD HandleCount;
  DWORD ProcessCount;
  DWORD ThreadCount;
};

typedef BOOL(WINAPI* EnumProcessesFn)(DWORD* pids, DWORD bytes, DWORD* needed);
typedef BOOL(WINAPI* EmptyWorkingSetFn)(HANDLE process);
typedef LONG(NTAPI* NtSetSystemInformationFn)(INT infoClass, PVOID info, ULONG length);
typedef BOOL(WINAPI* SetSystemFileCacheSizeFn)(SIZE_T minimum, SIZE_T maximum, DWORD flags);
typedef BOOL(WINAPI* GetProcessMemoryInfoFn)(HANDLE process, ProcessMemoryCounters* counters,
                                             DWORD size);
typedef BOOL(WINAPI* GetPerformanceInfoFn)(PerformanceInfo* info, DWORD size);
typedef LONG(NTAPI* NtQuerySystemInformationFn)(INT infoClass, PVOID info, ULONG length,
                                                PULONG returned);

// 与 SYSTEM_MEMORY_LIST_INFORMATION 同布局；只读待机列表各优先级的页数
struct MemoryListInfo {
  SIZE_T ZeroPageCount;
  SIZE_T FreePageCount;
  SIZE_T ModifiedPageCount;
  SIZE_T ModifiedNoWritePageCount;
  SIZE_T BadPageCount;
  SIZE_T PageCountByPriority[8];
  SIZE_T RepurposedPagesByPriority[8];
  SIZE_T Reserved;  // 系统实际写回 176 字节，多留一格避免长度不足被拒
};

const DWORD kProcessQueryInformation = 0x0400;
const DWORD kProcessSetQuota = 0x0100;
const DWORD kSynchronize = 0x00100000;  // WaitForSingleObject 校验进程是否还活着需要它
const DWORD kTokenAdjustPrivileges = 0x0020;
const DWORD kTokenQuery = 0x0008;
const DWORD kSePrivilegeEnabled = 0x0002;
const DWORD kErrorNotAllAssigned = 1300;
const DWORD kErrorAccessDenied = 5;

const INT kSystemMemoryListInformation = 80;
const INT kMemoryEmptyWorkingSets = 2;
const INT kMemoryFlushModifiedList = 3;
const INT kMemoryPurgeStandbyList = 4;
const INT kMemoryPurgeLowPriorityStandbyList = 5;

// 低于这个工作集的进程修剪了也不会有可感知的收益，直接放过
const SIZE_T kMinTrimWorkingSet = 16ull * 1024 * 1024;

template <typename T>
T resolve(HMODULE module, const char* name) {
  if (!module) return nullptr;
  return reinterpret_cast<T>(GetProcAddress(module, name));
}

HMODULE psapiModule() {
  static HMODULE module = nullptr;
  if (!module) module = LoadLibraryW(L"psapi.dll");
  return module;
}

HMODULE kernelModule() { return GetModuleHandleW(L"kernel32.dll"); }

HMODULE ntdllModule() { return GetModuleHandleW(L"ntdll.dll"); }

EnumProcessesFn enumProcessesFn() {
  static EnumProcessesFn fn = resolve<EnumProcessesFn>(psapiModule(), "EnumProcesses");
  return fn;
}

EmptyWorkingSetFn emptyWorkingSetFn() {
  static EmptyWorkingSetFn fn = resolve<EmptyWorkingSetFn>(psapiModule(), "EmptyWorkingSet");
  return fn;
}

NtSetSystemInformationFn ntSetSystemInformationFn() {
  static NtSetSystemInformationFn fn =
      resolve<NtSetSystemInformationFn>(ntdllModule(), "NtSetSystemInformation");
  return fn;
}

SetSystemFileCacheSizeFn setSystemFileCacheSizeFn() {
  static SetSystemFileCacheSizeFn fn =
      resolve<SetSystemFileCacheSizeFn>(kernelModule(), "SetSystemFileCacheSize");
  return fn;
}

GetProcessMemoryInfoFn getProcessMemoryInfoFn() {
  static GetProcessMemoryInfoFn fn =
      resolve<GetProcessMemoryInfoFn>(psapiModule(), "GetProcessMemoryInfo");
  return fn;
}

GetPerformanceInfoFn getPerformanceInfoFn() {
  static GetPerformanceInfoFn fn =
      resolve<GetPerformanceInfoFn>(psapiModule(), "GetPerformanceInfo");
  return fn;
}

NtQuerySystemInformationFn ntQuerySystemInformationFn() {
  static NtQuerySystemInformationFn fn =
      resolve<NtQuerySystemInformationFn>(ntdllModule(), "NtQuerySystemInformation");
  return fn;
}

std::string formatNtStatus(LONG status) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%08X",
                static_cast<unsigned int>(static_cast<unsigned long>(status) & 0xFFFFFFFFu));
  return buffer;
}

// 在自身令牌里启用一个特权；只有管理员才可能成功
bool enablePrivilege(const wchar_t* name) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), kTokenAdjustPrivileges | kTokenQuery, &token)) {
    return false;
  }
  bool ok = false;
  LUID luid{};
  if (LookupPrivilegeValueW(nullptr, name, &luid)) {
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = luid;
    privileges.Privileges[0].Attributes = kSePrivilegeEnabled;
    SetLastError(0);
    if (AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr) &&
        GetLastError() != kErrorNotAllAssigned) {
      ok = true;
    }
  }
  CloseHandle(token);
  return ok;
}

// 特权是进程级的，启用一次就一直有效：同一次清理里每步都重开令牌没有意义，这里缓存结果
bool enablePrivilegeOnce(const wchar_t* name) {
  static std::mutex guard;
  static std::map<std::wstring, bool> cache;
  std::lock_guard<std::mutex> lock(guard);
  std::wstring key = name;
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  bool ok = enablePrivilege(name);
  cache[key] = ok;
  return ok;
}

// 调用 NtSetSystemInformation 执行系统内存列表操作
bool setMemoryList(INT command, const std::wstring& privilege, std::string* error) {
  if (!enablePrivilegeOnce(privilege.c_str())) {
    *error = "未能启用特权 " + qy::toUtf8(privilege);
    return false;
  }
  NtSetSystemInformationFn fn = ntSetSystemInformationFn();
  if (!fn) {
    *error = "系统未导出 NtSetSystemInformation";
    return false;
  }
  INT value = command;
  LONG status = fn(kSystemMemoryListInformation, &value, static_cast<ULONG>(sizeof(value)));
  if (status == 0) return true;
  if ((static_cast<unsigned long>(status) & 0xFFFFFFFFu) == 0xC0000022u) {
    *error = "系统拒绝访问（需要管理员权限）";
  } else {
    *error = "NTSTATUS " + formatNtStatus(status);
  }
  return false;
}

std::wstring profilePrivilege() { return L"SeProfileSingleProcessPrivilege"; }

std::vector<DWORD> enumeratePids() {
  std::vector<DWORD> pids;
  EnumProcessesFn fn = enumProcessesFn();
  if (!fn) return pids;

  DWORD count = 2048;
  while (count <= 65536) {
    std::vector<DWORD> buffer(count, 0);
    DWORD needed = 0;
    if (!fn(buffer.data(), static_cast<DWORD>(buffer.size() * sizeof(DWORD)), &needed)) {
      return pids;
    }
    size_t used = needed / sizeof(DWORD);
    if (used < count) {
      pids.assign(buffer.begin(), buffer.begin() + used);
      return pids;
    }
    count *= 2;
  }
  return pids;
}

// ---------------------------------------------------------------- 清理动作

// 自身进程树：清理自己的 WebView2 子进程会让界面立刻重新缺页，清理完反而更卡
std::vector<DWORD> selfProcessTree() {
  std::vector<DWORD> tree;
  tree.push_back(GetCurrentProcessId());

  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return tree;

  std::map<DWORD, DWORD> parents;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (Process32FirstW(snapshot, &entry)) {
    do {
      parents[entry.th32ProcessID] = entry.th32ParentProcessID;
    } while (Process32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);

  for (size_t index = 0; index < tree.size(); ++index) {
    DWORD parent = tree[index];
    for (const auto& item : parents) {
      if (item.second != parent) continue;
      if (item.first == parent) continue;
      if (std::find(tree.begin(), tree.end(), item.first) != tree.end()) continue;
      tree.push_back(item.first);
    }
  }
  return tree;
}

SIZE_T processWorkingSet(HANDLE process) {
  GetProcessMemoryInfoFn fn = getProcessMemoryInfoFn();
  if (!fn) return 0;
  ProcessMemoryCounters counters{};
  counters.cb = sizeof(counters);
  if (!fn(process, &counters, sizeof(counters))) return 0;
  return counters.WorkingSetSize;
}

// 这些进程被修剪后会直接可感知地变慢：桌面重绘、开始菜单、输入法、音频、
// 文件索引、搜索都要重新缺页，收益却几乎为零，一律放过
bool isGuardedImage(const std::wstring& imagePath) {
  static const char* kGuarded[] = {
      "explorer.exe",      "dwm.exe",          "lsass.exe",
      "csrss.exe",         "wininit.exe",      "services.exe",
      "winlogon.exe",      "smss.exe",         "ctfmon.exe",
      "audiodg.exe",       "fontdrvhost.exe",  "sihost.exe",
      "textinputhost.exe", "everything.exe",   "searchindexer.exe",
      "searchapp.exe",     "searchhost.exe",   "shellexperiencehost.exe",
      "startmenuexperiencehost.exe",
      // 安全软件被修剪只会让查杀/防护重新缺页变慢，收益为零
      "msmpeng.exe",       "nissrv.exe",       "mpdefendercoreservice.exe",
      "securityhealthservice.exe",
  };
  if (imagePath.empty()) return false;
  std::string name = qy::toUtf8(qy::fileName(imagePath));
  for (const char* guarded : kGuarded) {
    if (_stricmp(name.c_str(), guarded) == 0) return true;
  }
  return false;
}

// 待机列表当前占用的物理内存（字节）；系统不提供时返回 -1
double standbyBytes();

std::string trimProcessWorkingSets(const CleanContext& context, std::string* message) {
  EmptyWorkingSetFn empty = emptyWorkingSetFn();
  if (!empty) {
    *message = "系统未导出 EmptyWorkingSet";
    return "failed";
  }

  // 深度模式且已是管理员时，下一步的 MemoryEmptyWorkingSets 会统一回收所有可访问工作集，
  // 逐进程再走一遍只是重复打开句柄，这里直接让位
  if (isDeep(context) && context.admin) {
    *message = "深度模式由系统工作集统一回收，逐进程修剪本次跳过";
    return "skipped";
  }

  // 交还量用「本步前后系统可用内存的实际增量」衡量。
  // 不能把各进程 WorkingSetSize 相加：共享 DLL / 共享内存会被每个进程各算一次，
  // 16 GB 的机器也能加出十几 GB，属于重复计数。
  MemoryStatus beforeStatus{};
  if (!memoryStatus(&beforeStatus)) beforeStatus.available = 0;

  std::vector<DWORD> ownTree = selfProcessTree();

  int trimmed = 0;
  int small = 0;
  int guarded = 0;
  int protectedCount = 0;
  int excluded = 0;
  int failed = 0;

  for (DWORD pid : enumeratePids()) {
    if (pid == 0 || pid == 4) continue;
    if (std::find(ownTree.begin(), ownTree.end(), pid) != ownTree.end()) {
      ++excluded;
      continue;
    }
    if (pid == context.foregroundPid) {
      ++excluded;  // 前台程序正在用，修剪只会让它重新缺页、肉眼卡顿
      continue;
    }

    HANDLE process = OpenProcess(kProcessQueryInformation | kProcessSetQuota | kSynchronize, FALSE, pid);
    if (!process) {
      // 受保护进程 / 其他用户进程 / 已退出进程，都归入跳过
      ++protectedCount;
      continue;
    }

    // EnumProcesses 与 OpenProcess 之间进程可能已退出、PID 可能被复用：
    // 只处理仍存活、且能确认映像路径的进程，确认不了的一律不碰
    if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) {
      ++protectedCount;
      CloseHandle(process);
      continue;
    }
    wchar_t imagePath[512] = {0};
    DWORD imageLength = static_cast<DWORD>(sizeof(imagePath) / sizeof(imagePath[0]));
    if (!QueryFullProcessImageNameW(process, 0, imagePath, &imageLength)) {
      ++protectedCount;
      CloseHandle(process);
      continue;
    }
    if (isGuardedImage(imagePath)) {
      ++guarded;
      CloseHandle(process);
      continue;
    }

    SIZE_T workingSet = processWorkingSet(process);
    if (workingSet > 0 && workingSet < kMinTrimWorkingSet) {
      ++small;
      CloseHandle(process);
      continue;
    }

    if (empty(process)) {
      ++trimmed;
    } else {
      ++failed;
    }
    CloseHandle(process);
  }

  // 轻度模式在管理员下顺带回收低优先级待机列表；深度模式由 standby-list 步骤统一处理
  bool purgedLow = false;
  double standbyBefore = -1;
  double standbyAfter = -1;
  std::string purgeError;
  if (trimmed > 0 && !isDeep(context) && context.admin) {
    standbyBefore = standbyBytes();
    purgedLow = setMemoryList(kMemoryPurgeLowPriorityStandbyList, profilePrivilege(), &purgeError);
    standbyAfter = purgedLow ? standbyBytes() : -1;
    if (context.metrics) {
      context.metrics->standbyBefore = standbyBefore;
      context.metrics->standbyAfter = standbyAfter;
    }
  }

  MemoryStatus afterStatus{};
  double handedBack = 0;
  if (memoryStatus(&afterStatus) && afterStatus.available > beforeStatus.available) {
    handedBack = afterStatus.available - beforeStatus.available;
  }
  if (context.metrics) context.metrics->trimmedBytes = handedBack;

  std::string text;
  std::string status;
  if (trimmed == 0) {
    text = "没有符合条件可修剪的进程（跳过 " + std::to_string(excluded) + " 个自身/前台进程、" +
           std::to_string(guarded) + " 个系统关键进程、" + std::to_string(small) +
           " 个小工作集进程、" + std::to_string(protectedCount) + " 个受保护进程";
    if (failed) text += "，" + std::to_string(failed) + " 个失败";
    text += "）";
    status = "skipped";
  } else {
    text = "已修剪 " + std::to_string(trimmed) + " 个进程";
    text += handedBack >= 1024.0 * 1024.0 ? "（可用内存 +" + formatBytes(handedBack) + "）"
                                          : "（可用内存无明显变化）";
    if (excluded) text += "，跳过 " + std::to_string(excluded) + " 个自身/前台进程";
    if (guarded) text += "，" + std::to_string(guarded) + " 个系统关键进程";
    if (small) text += "，" + std::to_string(small) + " 个小工作集进程";
    if (protectedCount) text += "，" + std::to_string(protectedCount) + " 个受保护进程";
    if (failed) text += "，" + std::to_string(failed) + " 个失败";
    status = failed == 0 ? "done" : "partial";
  }

  // 待机回收结果如实描述：测到没变化就不说「已回收」
  if (!isDeep(context) && context.admin) {
    if (trimmed > 0 && purgedLow) {
      if (standbyBefore >= 0 && standbyAfter >= 0) {
        double dropped = standbyBefore - standbyAfter;
        if (dropped > 16.0 * 1024 * 1024) {
          text += "；已回收低优先级待机缓存（" + formatBytes(standbyBefore) + " → " +
                  formatBytes(standbyAfter) + "）";
        } else {
          text += "；已尝试回收低优先级待机缓存，待机内存基本未变（" +
                  formatBytes(standbyBefore) + " → " + formatBytes(standbyAfter) + "）";
        }
      } else {
        text += "；已请求回收低优先级待机缓存（系统未提供占用，无法核对效果）";
      }
    } else if (trimmed > 0) {
      text += "（低优先级待机缓存未回收：" + (purgeError.empty() ? "未知原因" : purgeError) + "）";
    }
  } else if (!context.admin) {
    text += "（管理员权限下可进一步回收待机缓存）";
  }

  *message = text;
  return status;
}

std::string emptySystemWorkingSets(const CleanContext&, std::string* message) {
  std::string error;
  if (setMemoryList(kMemoryEmptyWorkingSets, profilePrivilege(), &error)) {
    *message = "已清空系统工作集";
    return "done";
  }
  *message = error;
  return "failed";
}

// 系统缓存的实际占用（字节）；GetSystemFileCacheSize 返回的是配置上限，不能当占用用
SIZE_T systemCacheBytes() {
  GetPerformanceInfoFn fn = getPerformanceInfoFn();
  if (!fn) return 0;
  PerformanceInfo info{};
  info.cb = sizeof(info);
  if (!fn(&info, sizeof(info))) return 0;
  return info.SystemCache * info.PageSize;
}

// 待机列表当前占用的物理内存（字节）；系统不提供时返回 -1，界面就不展示这一项
double standbyBytes() {
  NtQuerySystemInformationFn query = ntQuerySystemInformationFn();
  GetPerformanceInfoFn perf = getPerformanceInfoFn();
  if (!query || !perf) return -1;

  MemoryListInfo info{};
  ULONG returned = 0;
  if (query(kSystemMemoryListInformation, &info, static_cast<ULONG>(sizeof(info)), &returned) != 0) {
    return -1;
  }
  // 长度不够说明系统写回的布局比预期短，宁可不显示也不报错误数字
  if (returned < (5 + 8) * sizeof(SIZE_T)) return -1;

  PerformanceInfo base{};
  base.cb = sizeof(base);
  if (!perf(&base, sizeof(base))) return -1;

  double pages = 0;
  for (SIZE_T count : info.PageCountByPriority) pages += static_cast<double>(count);
  return pages * static_cast<double>(base.PageSize);
}

std::string clearFileCache(const CleanContext& context, std::string* message) {
  if (!enablePrivilegeOnce(L"SeIncreaseQuotaPrivilege")) {
    *message = "未能启用 SeIncreaseQuotaPrivilege（需要管理员权限）";
    return "failed";
  }
  SetSystemFileCacheSizeFn fn = setSystemFileCacheSizeFn();
  if (!fn) {
    *message = "系统未导出 SetSystemFileCacheSize";
    return "failed";
  }

  SIZE_T before = systemCacheBytes();

  SetLastError(0);
  // SIZE_T(-1) 是社区惯用的“按系统策略收缩缓存”写法，实际是否生效要靠前后对比确认
  if (!fn(static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0)) {
    DWORD error = GetLastError();
    if (error == kErrorAccessDenied) {
      *message = "系统拒绝访问（需要管理员权限）";
    } else {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "SetSystemFileCacheSize 失败，错误码 %lu",
                    static_cast<unsigned long>(error));
      *message = buffer;
    }
    return "failed";
  }

  SIZE_T after = systemCacheBytes();
  if (context.metrics) {
    context.metrics->cacheBefore = static_cast<double>(before);
    context.metrics->cacheAfter = static_cast<double>(after);
  }
  if (before == 0 || after == 0) {
    *message = "已请求清空系统文件缓存（系统未提供缓存占用，无法核对效果）";
    return "done";
  }

  // 缓存收缩不到 10% 就按“没真正清掉”处理，别在界面上谎报成功
  if (after > before - before / 10) {
    *message = "系统未实际收缩文件缓存（" + formatBytes(static_cast<double>(before)) + " → " +
               formatBytes(static_cast<double>(after)) + "，受系统策略限制）";
    return "partial";
  }

  *message = "已清空系统文件缓存（" + formatBytes(static_cast<double>(before)) + " → " +
             formatBytes(static_cast<double>(after)) + "）";
  return "done";
}

std::string flushModifiedPageList(const CleanContext&, std::string* message) {
  std::string error;
  if (setMemoryList(kMemoryFlushModifiedList, profilePrivilege(), &error)) {
    *message = "已刷新已修改页面列表";
    return "done";
  }
  *message = error;
  return "failed";
}

std::string purgeStandbyList(const CleanContext& context, std::string* message) {
  double standbyBefore = standbyBytes();
  std::string error;
  bool normal = setMemoryList(kMemoryPurgeStandbyList, profilePrivilege(), &error);
  std::string lowError;
  bool low = setMemoryList(kMemoryPurgeLowPriorityStandbyList, profilePrivilege(), &lowError);
  double standbyAfter = (normal || low) ? standbyBytes() : -1;

  if (context.metrics) {
    context.metrics->standbyBefore = standbyBefore;
    context.metrics->standbyAfter = standbyAfter;
  }

  if (normal || low) {
    if (normal && low) {
      *message = "已释放待机内存列表（含低优先级缓存）";
    } else if (normal) {
      *message = "已释放待机内存列表";
    } else {
      *message = "已释放低优先级待机缓存（常规列表未响应）";
    }
    if (standbyBefore >= 0 && standbyAfter >= 0 && standbyBefore > standbyAfter) {
      *message += "（" + formatBytes(standbyBefore) + " → " + formatBytes(standbyAfter) + "）";
    }
    return "done";
  }
  *message = error.empty() ? lowError : error;
  return "failed";
}

}  // namespace

/* ------------------------------------------------------------- 步骤定义 */

const std::vector<StepDef>& steps() {
  static const std::vector<StepDef> table = {
      {"trim", "修剪进程工作集", "让各进程交还闲置物理内存，不影响运行", false, false,
       trimProcessWorkingSets},
      {"system-working-set", "清空系统工作集", "回收系统缓存占用的工作集内存", true, true,
       emptySystemWorkingSets},
      {"file-cache", "清空系统文件缓存", "按系统策略回收文件缓存，读写过的文件仍在磁盘上", true, true,
       clearFileCache},
      {"modified-pages", "刷新已修改页面列表", "把已修改页面写回磁盘，释放这部分物理内存", true, true,
       flushModifiedPageList},
      {"standby-list", "释放待机内存列表", "回收处于待机状态的缓存页", true, true, purgeStandbyList},
  };
  return table;
}

bool isAdmin() {
  SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
  PSID administrators = nullptr;
  if (!AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &administrators)) {
    return false;
  }
  BOOL member = FALSE;
  CheckTokenMembership(nullptr, administrators, &member);
  FreeSid(administrators);
  return member != FALSE;
}

bool memoryStatus(MemoryStatus* out) {
  MEMORYSTATUSEX status{};
  status.dwLength = sizeof(status);
  if (!GlobalMemoryStatusEx(&status)) return false;
  out->total = static_cast<double>(status.ullTotalPhys);
  out->available = static_cast<double>(status.ullAvailPhys);
  out->load = static_cast<int>(status.dwMemoryLoad);
  return true;
}

/* --------------------------------------------------------------- 一次清理 */

// 等系统把释放动作落地：短轮询取峰值，固定 900ms 一次采样会低估释放量
MemoryStatus settleAfterRelease(const MemoryStatus& before, bool silent) {
  MemoryStatus peak = before;
  int stable = 0;
  auto deadline = std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(silent ? 1200 : 2500);

  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    MemoryStatus sample{};
    if (!memoryStatus(&sample)) continue;
    if (sample.available > peak.available) peak = sample;
    // 连续三次都贴着峰值，说明已经稳定
    if (peak.available > 0 &&
        std::fabs(sample.available - peak.available) <= peak.available * 0.005) {
      if (++stable >= 3) break;
    } else {
      stable = 0;
    }
  }
  return peak;
}

Json runCleanup(const std::string& depth, const CleanCallbacks& callbacks) {
  const bool deep = depth == "deep";
  const bool admin = isAdmin();
  // 静默清理（启动器 --clean）没有界面要喂节奏，固定等待全部省掉
  const bool silent = !callbacks.onStepStart && !callbacks.onStepResult;

  MemoryStatus before{};
  if (!memoryStatus(&before)) {
    before.total = 0;
    before.available = 0;
  }

  CleanContext context;
  context.depth = depth;
  context.admin = admin;
  context.foregroundPid = callbacks.foregroundPid;
  context.silent = silent;

  CleanMetrics metrics;
  context.metrics = &metrics;

  auto started = std::chrono::steady_clock::now();
  Json items = Json::array();

  const std::vector<StepDef>& table = steps();
  for (size_t index = 0; index < table.size(); ++index) {
    const StepDef& step = table[index];
    if (callbacks.onStepStart) callbacks.onStepStart(static_cast<int>(index));

    std::string status;
    std::string message;
    if (step.deepOnly && !deep) {
      status = "excluded";
      message = "轻度清理不执行此项，切换深度清理才会执行";
    } else if (step.requiresAdmin && !admin) {
      status = "skipped";
      message = "需要管理员权限，本次已跳过";
    } else {
      // 单步异常不影响后续步骤（引擎内部只用 Win32 调用，这里兜住意外返回）
      status = step.run(context, &message);
      if (status.empty()) {
        status = "failed";
        message = "清理项没有返回结果";
      }
    }

    Json item = Json::object();
    item.set("key", step.key);
    item.set("title", step.title);
    item.set("status", status);
    item.set("message", message);
    item.set("requires_admin", step.requiresAdmin);
    items.push(item);

    if (callbacks.onStepResult) {
      callbacks.onStepResult(static_cast<int>(index), status, message);
    }

    // 让界面能看清每一步的切换，也给系统一点回收时间；未启用项与静默清理都无需等待
    if (!silent && status != "excluded") {
      std::this_thread::sleep_for(std::chrono::milliseconds(180));
    }
  }

  MemoryStatus after = settleAfterRelease(before, silent);

  Json counts = Json::object();
  counts.set("done", 0);
  counts.set("partial", 0);
  counts.set("excluded", 0);
  counts.set("skipped", 0);
  counts.set("failed", 0);
  for (size_t i = 0; i < items.items().size(); ++i) {
    std::string status = items.items()[i].strAt("status");
    double value = counts.numAt(status, 0);
    counts.set(status, value + 1);
  }

  double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

  Json result = Json::object();
  result.set("depth", deep ? "deep" : "light");
  result.set("admin", admin);
  result.set("before", before.available);
  result.set("after", after.available);
  result.set("delta", after.available - before.available);
  result.set("total", after.total);
  result.set("load", after.load);
  result.set("elapsed", elapsed);
  result.set("counts", counts);
  result.set("items", items);

  // 分项度量：只写真正测到的项（-1 表示本次没执行 / 系统不提供），旧字段一律不动
  Json metricsJson = Json::object();
  if (metrics.trimmedBytes >= 0) metricsJson.set("trimmed_bytes", metrics.trimmedBytes);
  if (metrics.standbyBefore >= 0) metricsJson.set("standby_before", metrics.standbyBefore);
  if (metrics.standbyAfter >= 0) metricsJson.set("standby_after", metrics.standbyAfter);
  if (metrics.cacheBefore >= 0) metricsJson.set("cache_before", metrics.cacheBefore);
  if (metrics.cacheAfter >= 0) metricsJson.set("cache_after", metrics.cacheAfter);
  result.set("metrics", metricsJson);
  return result;
}

}  // namespace mc
