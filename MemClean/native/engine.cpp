// 内存清理引擎：只做三类可安全执行的释放动作。
//   1. 修剪各进程工作集（EmptyWorkingSet）
//   2. 清空系统工作集 / 刷新已修改页面 / 释放待机列表（NtSetSystemInformation）
//   3. 清空系统文件缓存（SetSystemFileCacheSize）
// 不结束任何进程、不改页文件配置、不改系统设置；每一步都回报明确的结果与原因。
#include "memclean.h"

#include <shlobj.h>
#include <shellapi.h>

#include <chrono>
#include <thread>

#include "util.h"

#pragma GCC diagnostic ignored "-Wcast-function-type"

namespace mc {

namespace {

typedef BOOL(WINAPI* EnumProcessesFn)(DWORD* pids, DWORD bytes, DWORD* needed);
typedef BOOL(WINAPI* EmptyWorkingSetFn)(HANDLE process);
typedef LONG(NTAPI* NtSetSystemInformationFn)(INT infoClass, PVOID info, ULONG length);
typedef BOOL(WINAPI* SetSystemFileCacheSizeFn)(SIZE_T minimum, SIZE_T maximum, DWORD flags);

const DWORD kProcessQueryInformation = 0x0400;
const DWORD kProcessSetQuota = 0x0100;
const DWORD kTokenAdjustPrivileges = 0x0020;
const DWORD kTokenQuery = 0x0008;
const DWORD kSePrivilegeEnabled = 0x0002;
const DWORD kErrorNotAllAssigned = 1300;
const DWORD kErrorAccessDenied = 5;

const INT kSystemMemoryListInformation = 80;
const INT kMemoryEmptyWorkingSets = 2;
const INT kMemoryFlushModifiedList = 3;
const INT kMemoryPurgeStandbyList = 4;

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

// 调用 NtSetSystemInformation 执行系统内存列表操作
bool setMemoryList(INT command, const std::wstring& privilege, std::string* error) {
  if (!enablePrivilege(privilege.c_str())) {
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

std::string trimProcessWorkingSets(std::string* message) {
  EmptyWorkingSetFn empty = emptyWorkingSetFn();
  if (!empty) {
    *message = "系统未导出 EmptyWorkingSet";
    return "failed";
  }

  DWORD ownPid = GetCurrentProcessId();
  int trimmed = 0;
  int skipped = 0;
  int failed = 0;

  for (DWORD pid : enumeratePids()) {
    if (pid == 0 || pid == 4 || pid == ownPid) continue;
    HANDLE process = OpenProcess(kProcessQueryInformation | kProcessSetQuota, FALSE, pid);
    if (!process) {
      // 受保护进程 / 其他用户进程 / 已退出进程，都归入跳过
      ++skipped;
      continue;
    }
    if (empty(process)) {
      ++trimmed;
    } else {
      ++failed;
    }
    CloseHandle(process);
  }

  if (trimmed == 0) {
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "没有可修剪的进程（跳过 %d 个受保护进程）", skipped);
    *message = buffer;
    return "failed";
  }

  std::string text = "已修剪 " + std::to_string(trimmed) + " 个进程，跳过 " +
                     std::to_string(skipped) + " 个受保护进程";
  if (failed) text += "，" + std::to_string(failed) + " 个失败";
  if (!isAdmin()) text += "（系统进程需管理员）";
  *message = text;
  return failed == 0 ? "done" : "partial";
}

std::string emptySystemWorkingSets(std::string* message) {
  std::string error;
  if (setMemoryList(kMemoryEmptyWorkingSets, profilePrivilege(), &error)) {
    *message = "已清空系统工作集";
    return "done";
  }
  *message = error;
  return "failed";
}

std::string clearFileCache(std::string* message) {
  if (!enablePrivilege(L"SeIncreaseQuotaPrivilege")) {
    *message = "未能启用 SeIncreaseQuotaPrivilege（需要管理员权限）";
    return "failed";
  }
  SetSystemFileCacheSizeFn fn = setSystemFileCacheSizeFn();
  if (!fn) {
    *message = "系统未导出 SetSystemFileCacheSize";
    return "failed";
  }
  SetLastError(0);
  // SIZE_T(-1) 表示按系统策略清空缓存工作集
  if (fn(static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0)) {
    *message = "已清空系统文件缓存";
    return "done";
  }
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

std::string flushModifiedPageList(std::string* message) {
  std::string error;
  if (setMemoryList(kMemoryFlushModifiedList, profilePrivilege(), &error)) {
    *message = "已刷新已修改页面列表";
    return "done";
  }
  *message = error;
  return "failed";
}

std::string purgeStandbyList(std::string* message) {
  std::string error;
  if (setMemoryList(kMemoryPurgeStandbyList, profilePrivilege(), &error)) {
    *message = "已释放待机内存列表";
    return "done";
  }
  *message = error;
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

bool isAdmin() { return IsUserAnAdmin() != FALSE; }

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

Json runCleanup(const std::string& depth, const CleanCallbacks& callbacks) {
  const bool deep = depth == "deep";
  const bool admin = isAdmin();

  MemoryStatus before{};
  if (!memoryStatus(&before)) {
    before.total = 0;
    before.available = 0;
  }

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
      status = step.run(&message);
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

    // 让界面能看清每一步的切换，也给系统一点回收时间；未启用项无需等待
    if (status != "excluded") std::this_thread::sleep_for(std::chrono::milliseconds(180));
  }

  // 释放动作由系统异步完成，稍等一下再取可用内存
  std::this_thread::sleep_for(std::chrono::milliseconds(900));
  MemoryStatus after{};
  if (!memoryStatus(&after)) after = before;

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
  return result;
}

}  // namespace mc
