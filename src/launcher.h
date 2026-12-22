// 启动器的数据层：条目、设置、种子、启动链路与清理动作。
#pragma once

#include <windows.h>

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "json.h"

namespace qy {

struct AppEntry {
  std::string id;
  std::string name;
  std::string path;
  std::string relative;
  std::string launchType;
  std::string args;
  std::string note;
  bool favorite = false;
  std::string addedAt;
  std::string lastLaunchedAt;  // 空字符串表示从未启动
  double order = 0.0;
};

struct Settings {
  std::string theme = "midnight";
  std::string icon = "icon-01";
  int seedVersion = 0;
};

class Launcher {
 public:
  Launcher();

  void setOwnerWindow(HWND window) { owner_ = window; }
  void setIconChangedCallback(std::function<void()> callback) { onIconChanged_ = std::move(callback); }

  // 目录
  const std::wstring& appRoot() const { return appRoot_; }
  const std::wstring& rendererDir() const { return rendererDir_; }
  const std::wstring& dataDir() const { return dataDir_; }
  const std::wstring& appsDir() const { return appsDir_; }
  const std::wstring& assetsDir() const { return assetsDir_; }
  const std::wstring& logDir() const { return logDir_; }
  const std::wstring& runtimeDir() const { return runtimeDir_; }
  const std::wstring& externDir() const { return externDir_; }
  const std::wstring& settingsPath() const { return settingsPath_; }

  void seedApps();
  // 历史图标是 1024px 原画（单张 1 MB 以上），超过阈值的就地重压成 128px
  void compactIcons(size_t maxBytes);
  // 视频下载器的 Playwright 依赖 runtime\python，缺失时只记日志
  void warnMissingVideoRuntime();
  Settings readSettings();
  bool saveSettings(const Settings& settings);

  // 内存清理改为原生版后，把老 python 条目就地迁移（幂等，可重复调用）
  void ensureMemCleanApp();
  // 其余已完成 C++ 原生化的工具（连点器）：bin\<同名>.exe 存在时就地迁移老条目
  void ensureNativeApp();
  // 监控器同理（幂等，可重复调用）
  void ensureMonitorApp();
  // 外部工具：补齐新增 exe，并清掉指向旧目录的同名重复条目
  void ensureExternApps();

  // 与渲染层一一对应的方法分发，返回 JSON 结果
  Json dispatch(const std::string& method, const Json& args);

  // 供托盘/主窗口使用
  std::wstring iconPngPath(const std::string& iconId) const;
  // 把设置里选中的主图标重打包成 ICO，窗口与托盘固定从这里加载
  bool syncMainIcon(const std::string& iconId);
  std::wstring mainIconPath() const;

 private:
  void resolveRoots();
  std::vector<AppEntry> loadApps();
  bool saveApp(AppEntry entry);
  bool patchApp(const std::string& id, const Json& patch);
  void removeApp(const std::string& id);
  std::wstring appDir(const std::string& id) const;
  std::wstring metaFile(const std::string& id) const;
  std::wstring iconFile(const std::string& id) const;
  double nextOrder(const std::vector<AppEntry>& apps);

  Json resolveApps();
  Json appToJson(const AppEntry& entry);
  std::string iconUrl(const std::string& id) const;

  int addPrograms(const std::vector<std::wstring>& paths);
  void cacheIcon(const std::string& id, const std::wstring& target);
  void cacheIconForSource(const std::string& id, const std::wstring& dir);

  Json launch(const std::string& id);
  Json launchFromSource(const AppEntry& entry);
  Json runMemCleanSilent();

  std::vector<std::wstring> scanExternExes(const std::wstring& dir);
  AppEntry resolveExternName(const std::wstring& exePath);
  // 文件选择框必须在 UI 线程上、且不持锁调用（模态期间会阻塞其他 IPC）
  std::vector<std::wstring> pickPrograms(HWND owner);

  HWND owner_ = nullptr;
  std::function<void()> onIconChanged_;
  std::mutex mutex_;
  std::wstring appRoot_;
  std::wstring rendererDir_;
  std::wstring dataDir_;
  std::wstring appsDir_;
  std::wstring logDir_;
  std::wstring runtimeDir_;
  std::wstring externDir_;
  std::wstring assetsDir_;
  std::wstring toolsDir_;
  std::wstring settingsPath_;
};

}  // namespace qy
