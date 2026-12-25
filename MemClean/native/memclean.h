// 内存清理原生版：清理引擎、配置/结果存储与页面宿主。
// 原来的 Python 版（main.py / memory_cleaner.py / store.py / gui.py）只作为参考，
// 行为、字段与落盘格式在这里逐项对齐，保证启动器静默清理与旧结果文件都还能用。
#pragma once

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "json.h"

namespace mc {

using qy::Json;

extern const wchar_t* const kAppName;      // 内存清理
extern const wchar_t* const kWindowClass;  // MemCleanNativeWindow
extern const wchar_t* const kPageHost;     // app.memclean.local

/* ------------------------------------------------------------- 路径 */

struct Paths {
  std::wstring appDir;     // MemClean 目录
  std::wstring dataDir;    // <appDir>\data
  std::wstring configFile; // <appDir>\config.json
  std::wstring resultFile; // <appDir>\data\last-result.json
  std::wstring pageDir;    // <appDir>\src
  std::wstring logsDir;    // <appDir>\logs
};

// 以 exe 所在目录为起点找回 MemClean 根目录（bin 的上一级）
Paths resolvePaths();
extern Paths gPaths;

/* --------------------------------------------------------------- 存储 */

const int kDefaultInterval = 60;

// 读配置：{enabled, intervalMinutes, paused, depth, configured}
Json loadConfig();
// 合并写配置，返回新的完整配置（configured 只是读取时的派生状态，不写回）
Json saveConfig(const Json& patch);
// 落盘一次清理结果，补上 at / mode 后返回
Json saveResult(const Json& result, const std::string& mode);
// 最近一次结果，缺失或格式不对返回 null Json
Json loadLastResult();
// 给启动器等外部调用方写的单次报告：{"ok":true,"result":{...}}
bool writeReport(const std::wstring& path, const Json& result);

std::string formatBytes(double value);
std::string formatMinutes(int minutes);
std::string summaryText(const Json& result);
std::string timeText(const std::string& isoText);

/* --------------------------------------------------------------- 引擎 */

struct MemoryStatus {
  double total = 0;
  double available = 0;
  int load = 0;
};

bool isAdmin();
bool memoryStatus(MemoryStatus* out);

// 一次清理的量化分项：修剪步骤前后可用内存的实际增量、待机列表占用、文件缓存占用。
// -1 表示这一项本次没有测到（跳过 / 未执行 / 系统不提供），界面据此决定是否展示
// trimmedBytes 取的是系统可用内存的前后差值，不是各进程工作集之和（后者会重复计算共享页）
struct CleanMetrics {
  double trimmedBytes = -1;
  double standbyBefore = -1;
  double standbyAfter = -1;
  double cacheBefore = -1;
  double cacheAfter = -1;
};

// 一次清理的运行上下文：深度、权限、前台进程（前台程序不修剪，避免用户看到卡顿）
struct CleanContext {
  std::string depth;        // light | deep
  bool admin = false;
  unsigned long foregroundPid = 0;
  bool silent = false;      // 静默清理（启动器 --clean）不节流、不等待界面节奏
  CleanMetrics* metrics = nullptr;  // 各步骤回报分项数据，可为空
};

inline bool isDeep(const CleanContext& context) { return context.depth == "deep"; }

struct StepDef {
  const char* key;
  const char* title;
  const char* hint;
  bool requiresAdmin;
  bool deepOnly;
  // 返回 done / partial / skipped / failed
  std::string (*run)(const CleanContext& context, std::string* message);
};

const std::vector<StepDef>& steps();

struct CleanCallbacks {
  std::function<void(int)> onStepStart;
  std::function<void(int, const std::string&, const std::string&)> onStepResult;
  unsigned long foregroundPid = 0;
};

// depth = light | deep；返回与 Python 版字段一致的 result
Json runCleanup(const std::string& depth, const CleanCallbacks& callbacks);

}  // namespace mc
