// 星页原生版：数据层（store / 附件 / 账号）与云端同步。
// 页面（HTML/CSS/JS）沿用 Electron 版的 src 目录，只把主进程换成这里的 C++。
#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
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

// 排队等待上传的附件：失败后按退避重试，attempts 记已失败次数
struct PendingUpload {
  std::string name;
  std::vector<unsigned char> bytes;
  int attempts = 0;
  double dueAt = 0;  // GetTickCount64 时间点，未到期先留在队列里
};

// 内嵌 WebView2Loader.dll 解压后的路径（exe 同目录没有 dll 时才用），没有则返回空串
std::wstring embeddedLoaderPath();

class App {
 public:
  App();
  ~App();

  // 把内嵌的页面（src 目录打包）与 WebView2Loader.dll 解压到 %APPDATA%\StarPage\runtime\，
  // 让单文件 exe 也能直接显示界面；没有内嵌资源（开发态）时返回 false，不影响 src 布局。
  bool unpackEmbedded();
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

  // 增量落盘：单条笔记一个文件，索引只存元信息与 id 顺序
  std::wstring notesDir() const;
  std::wstring notePathFor(const std::string& id) const;
  Json composeStore();  // 索引 + 笔记文件 → 完整 store（同时填充文本缓存）

  // ---------------------------------------------------------------- 数据
  Json loadStore();
  Json saveStore(const Json& payload);   // 整库保存（启动 / 登录 / 关闭等低频场景）
  Json saveDelta(const Json& payload);   // 增量保存：只带改动的笔记与顺序表  // {ok, at, cloud}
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
  // 拉到远端更新、库已被改写后回调，由 main 通知页面重新载入
  void setStoreChangedCallback(std::function<void()> callback) {
    storeChangedCallback_ = std::move(callback);
  }

  std::string accountKey() const;  // encodeURIComponent(账号)，未登录为 _local

  // 编辑器落盘后调用：标记待同步并延后推送（不阻塞界面）
  void schedulePush(int delayMs);

 private:
  void workerLoop();
  void healthTick(bool force);
  bool drainUploadQueue();  // 串行消化附件上传队列（工作线程内调用）
  bool pushStore(bool force, Json* result);
  bool pullIncremental();                                        // 只拉变化的笔记
  bool mergeRemote(std::string* error, std::set<std::string>* localWon); // 409 后拉全量按 updatedAt 合并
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
  // 清空内存里的 store 缓存（noteTexts / indexText / storeCache_），换账号或登出时调用
  void resetStoreMemory();
  // 清空待推送队列与 dirty 标记（换账号时不能把旧账号的删除/改动带去新账号）
  void clearPushState();
  // 网络请求返回后校验账号没被切换过，避免旧账号数据写进新账号目录
  bool accountStill(const std::string& account) const;

  std::wstring storeFile() const;
  std::wstring configFile() const;
  Json readStoreFile();
  bool writeStoreFile(const Json& data, std::string* error,
                      const std::set<std::string>* dirtyOnly = nullptr,
                      const std::set<std::string>* removedHint = nullptr);
  void pruneLocalOrphans(const Json& store);

  std::wstring dataDir_;
  std::wstring appRoot_;
  std::wstring runtimePage_;  // 内嵌页面解压目录（单文件 exe 时页面从这里加载）

  mutable std::mutex configMutex_;  // 账号 / 服务器 / 版本号 / 待同步标记
  std::string account_;
  std::string server_;
  double revision_ = 0;
  bool pending_ = false;
  bool online_ = false;
  bool pushing_ = false;

  mutable std::mutex storeMutex_;  // store 文件读写
  std::recursive_mutex saveMutex_;  // 保存串行化：增量、整库、登录写盘都不能交叉
  mutable std::mutex configFileMutex_;
  mutable std::mutex settingsMutex_;
  Json settingsMirror_ = Json::object();

  // 增量落盘的差异缓存：id → 上次落盘的笔记文本，避免重写未变的笔记
  Json storeCache_ = Json::object();
  bool storeCacheValid_ = false;
  std::map<std::string, std::string> noteTexts_;
  std::string indexText_;

  // 待推送的增量：改动 / 删除的笔记 id 与元信息标记
  mutable std::mutex pushMutex_;
  std::set<std::string> pushDirty_;
  std::set<std::string> pushDeleted_;
  bool pushMetaDirty_ = false;
  double lastSaveAt_ = 0;  // 最近一次落盘时刻，拉取前判断是否正好在打字
  // 最近一次与服务器成功交换数据的时间（epoch 毫秒，持久化到 config）：
  // 用它判断「本机这条笔记是否比远端那次删除更新」，避免把删除后又编辑的内容一起删掉
  double lastSyncAt_ = 0;
  // 界面侧真正保存的次数：拉取 / 冲突合并写盘不计入，用来判断拉取期间用户是否又编辑过
  std::atomic<unsigned long long> uiSaves_{0};
  std::atomic<bool> switching_{false};  // 登录/换库期间拒绝旧账号的落盘请求

  std::function<void()> storeChangedCallback_;

  mutable std::mutex attachMutex_;

  // 附件上传队列：交给唯一的工作线程串行上传。以前每张图单开线程，
  // 既不受退出流程管辖（析构后仍可能访问 App），也白费线程创建开销。
  mutable std::mutex uploadMutex_;
  std::vector<PendingUpload> uploadQueue_;

  // 登录 / 换账号后需要在后台补下的附件清单（不阻塞登录返回）
  bool attachmentsDue_ = false;  // 受 workerMutex_ 保护

  double lastPruneAt_ = 0;  // 孤儿附件清理上次执行时刻，避免每次保存都扫目录

  std::thread worker_;
  std::mutex workerMutex_;
  std::condition_variable workerSignal_;
  std::atomic<bool> stopping_{false};
  double pushDueAt_ = 0;
  double healthDueAt_ = 0;

  std::function<void()> statusCallback_;
};

}  // namespace sp
