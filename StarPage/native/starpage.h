// 星页原生版：数据层（store / 附件 / 账号）与云端同步。
// 页面（HTML/CSS/JS）沿用 Electron 版的 src 目录，只把主进程换成这里的 C++。
#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "json.h"

namespace sp {

using qy::Json;

extern const wchar_t* const kAppName;
extern const wchar_t* const kWindowClass;
extern const wchar_t* const kPageHost;    // 页面虚拟主机：https://app.starpage.local
extern const wchar_t* const kAttachHost;  // 附件虚拟主机：https://attach.starpage.local

// 附件名白名单（只允许 [A-Za-z0-9_.-]，且不含 ..）
bool isSafeAttachName(const std::string& name);
// 扫描笔记正文里仍在被引用的附件文件名
std::set<std::string> referencedAttachments(const Json& notes);
// 把渲染进程传来的 store 规范化成落盘格式（与 Electron 版 writeStore 等价）
Json normalizeStore(const Json& payload);

// 主题 id ↔ 系统外观 / 回退底色，与 Electron 版 main.js 的映射保持一致
const char* themeAppearance(const std::string& id);
const char* themeBackground(const std::string& id);
bool isValidTheme(const std::string& id);

struct HttpResult {
  int status = 0;
  std::string body;
  std::string error;
  bool ok() const { return status >= 200 && status < 300; }
};

class App {
 public:
  App();
  ~App();

  // 准备数据目录、读 config / store，并启动云端后台线程
  bool init(std::wstring* error);
  void shutdown();

  std::wstring dataDir() const { return dataDir_; }
  std::wstring appRoot() const { return appRoot_; }
  std::wstring pageDir() const;
  std::wstring logsDir() const;
  std::wstring attachDir() const;
  std::wstring attachBaseUrl() const;
  std::wstring attachPathFor(const std::string& name) const;

  // ---------------------------------------------------------------- 数据
  Json loadStore();
  Json saveStore(const Json& payload);  // {ok, at, cloud}
  std::string initialTheme();
  bool initialGlow();
  Json settingsMirror();
  void setSettingsMirror(const Json& settings);

  // -------------------------------------------------------------- 附件
  Json attachSave(const Json& payload);  // {ok,name,rel,url,size} / {ok:false,message}
  Json attachBase();
  Json attachOpenFolder();
  Json attachListOrphans();
  Json attachPrune(const Json& payload);

  // ------------------------------------------------------- 账号与同步
  Json authState();
  Json login(const Json& payload);  // {ok,store,account,server,status,attachBase} / {ok:false,message}
  Json logout();
  Json syncNow();
  void requestHealthCheck();

  // 云端状态变化（在线 / 待同步 / 已同步）后回调，由 main 投递到 UI 线程
  void setStatusCallback(std::function<void()> callback) { statusCallback_ = std::move(callback); }

  std::string accountKey() const;  // encodeURIComponent(账号)，未登录为 _local

  // 编辑器落盘后调用：标记待同步并延后推送（不阻塞界面）
  void schedulePush(int delayMs);

 private:
  void workerLoop();
  void healthTick(bool force);
  bool pushStore(bool force, Json* result);
  bool uploadAttachment(const std::string& name, const std::vector<unsigned char>& bytes);
  void pullAttachments();
  bool serverRequest(const std::wstring& method, const std::string& path,
                     const std::vector<std::pair<std::wstring, std::wstring>>& headers,
                     const std::string* body, int timeoutMs, HttpResult* out) const;
  std::wstring serverUrl(const std::string& path,
                         const std::vector<std::pair<std::string, std::string>>& query) const;

  Json configSnapshot() const;
  void updateConfig(const Json& patch);
  Json cloudStatus() const;

  std::wstring storeFile() const;
  std::wstring configFile() const;
  Json readStoreFile();
  bool writeStoreFile(const Json& data, std::string* error);
  void pruneLocalOrphans(const Json& store);

  std::wstring dataDir_;
  std::wstring appRoot_;

  mutable std::mutex configMutex_;  // 账号 / 服务器 / 版本号 / 待同步标记
  std::string account_;
  std::string server_;
  double revision_ = 0;
  bool pending_ = false;
  bool online_ = false;
  bool pushing_ = false;

  mutable std::mutex storeMutex_;  // store 文件读写
  mutable std::mutex configFileMutex_;
  mutable std::mutex settingsMutex_;
  Json settingsMirror_ = Json::object();

  mutable std::mutex attachMutex_;

  std::thread worker_;
  std::mutex workerMutex_;
  std::condition_variable workerSignal_;
  std::atomic<bool> stopping_{false};
  double pushDueAt_ = 0;
  double healthDueAt_ = 0;

  std::function<void()> statusCallback_;
};

}  // namespace sp
