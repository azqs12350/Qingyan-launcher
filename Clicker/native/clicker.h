// 连点器原生版：鼠标连点、按键序列执行、配置存取。
// 页面仍是 HTML/CSS/JS，由 WebView2 承载；这里只做原来 Python 主进程的那部分工作。
#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json.h"

namespace cl {

using qy::Json;

extern const wchar_t* const kAppName;
extern const wchar_t* const kWindowClass;
extern const wchar_t* const kPageHost;  // https://cl.clicker.local

// ------------------------------------------------------------ 按键名 ↔ 虚拟键
std::string keyNameFromVk(DWORD vk);
int vkFromKeyName(const std::string& name);
bool isExtendedKey(int vk);
// 把旧版 pynput 命名（ctrl_l / shift_r / page_up / cmd 等）收敛成规范名
std::string canonicalKeyName(const std::string& name);

// ------------------------------------------------------ 修饰键与组合触发键
enum { CL_MOD_CTRL = 1, CL_MOD_SHIFT = 2, CL_MOD_ALT = 4, CL_MOD_WIN = 8 };

bool isModifierVk(int vk);
// 修饰键占哪一位；不是修饰键返回 0
int modifierBitForVk(int vk);
// "Ctrl + Shift + K" / "k+ctrl" → "ctrl+shift+k"；纯修饰键或空返回 ""
std::string canonicalTrigger(const std::string& raw);
// 由键码与当时按住的修饰键拼出触发名，如 ctrl+k
std::string triggerFromVk(int vk, int modifierMask);

struct KeyStep {
  std::vector<int> keys;  // 单个键一步；组合键则是同时按下的多个键
};

// 输入被系统拒绝、目标窗口权限更高等情况下的提示回调
using WarningFn = std::function<void(const std::string& text)>;

// 连点目标：光标当前位置，或固定坐标（可加随机偏移）
struct ClickTarget {
  bool fixed = false;
  int x = 0;
  int y = 0;
  int jitter = 0;  // 每侧随机偏移像素
};

// 兼容两种写法：["a","b",["ctrl","c"]] 与 "a, b, ctrl+c, enter"
std::vector<KeyStep> parseSequence(const Json& sequence);
std::string keyStepText(const KeyStep& step);

// ---------------------------------------------------------------- 鼠标连点
class MouseClicker {
 public:
  using StatusFn = std::function<void(const std::string& state, long long count)>;
  ~MouseClicker();

  void setStatusCallback(StatusFn callback) { status_ = std::move(callback); }
  void setWarningCallback(WarningFn callback) { warning_ = std::move(callback); }

  // intervalMs 已做下限保护；button 为 left / right / middle；maxClicks 0 表示无限
  // holdMs 是按下到抬起的停留时长（0 表示立刻抬起）
  bool start(int intervalMs, const std::string& button, long long maxClicks, int holdMs,
             const ClickTarget& target = ClickTarget());
  bool stop();
  bool running() const { return running_.load(); }
  long long count() const { return count_.load(); }

 private:
  void loop(int intervalMs, DWORD downFlag, DWORD upFlag, long long maxClicks, int holdMs,
            ClickTarget target);
  void report(const std::string& state, long long count);
  void warn(const std::string& text);
  void waitUntil(std::chrono::steady_clock::time_point deadline);

  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable signal_;
  std::atomic<bool> running_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<long long> count_{0};
  StatusFn status_;
  WarningFn warning_;
};

// -------------------------------------------------------------- 按键序列执行
class KeyboardPlayer {
 public:
  using DoneFn = std::function<void()>;
  ~KeyboardPlayer();

  void setDoneCallback(DoneFn callback) { done_ = std::move(callback); }
  void setWarningCallback(WarningFn callback) { warning_ = std::move(callback); }

  // repeat 0 表示无限循环
  bool execute(const std::vector<KeyStep>& steps, int intervalMs, int repeat);
  void stop();
  bool running() const { return running_.load(); }

 private:
  void loop(std::vector<KeyStep> steps, int intervalMs, int repeat);
  void waitUntil(std::chrono::steady_clock::time_point deadline);

  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable signal_;
  std::atomic<bool> running_{false};
  std::atomic<bool> stopping_{false};
  DoneFn done_;
  WarningFn warning_;
};

// ------------------------------------------------------------------- 数据层
class App {
 public:
  // 准备数据目录并读取配置；首次运行会把旧的 Clicker\config.json 迁移过来
  bool init(std::wstring* error);

  std::wstring dataDir() const { return dataDir_; }
  std::wstring logsDir() const;
  std::wstring pageDir() const;
  std::wstring cacheDir() const;

  Json configSnapshot() const;
  Json mappings() const;

  Json saveClickSettings(const Json& payload);  // 返回 {ok, config}
  Json saveMappings(const Json& payload);       // {ok, mappings}
  Json saveOptions(const Json& payload);        // 拦截开关 / 进程白名单 / 热键 / 自启
  void saveWindowPlacement(int x, int y, int width, int height);

  bool hotkeysEnabled() const;
  bool swallowTriggers() const;
  bool autostart() const;
  // 逗号分隔的进程名（不含 .exe），空表示不限制
  std::string processFilter() const;
  void setAutostartFlag(bool enabled);

 private:
  Json readConfigFile();
  void writeConfigLocked();
  static Json normalizeConfig(const Json& raw);

  std::wstring dataDir_;
  std::wstring appRoot_;
  mutable std::mutex mutex_;
  Json config_ = Json::object();
};

}  // namespace cl
