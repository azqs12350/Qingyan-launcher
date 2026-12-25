// 云端同步：登录、拉取、推送、附件上传 / 补下，全部走 WinHTTP，不依赖第三方库。
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <set>

#include "starpage.h"
#include "util.h"

namespace sp {

namespace {

/** 当前时间的 epoch 毫秒，用来和页面的 note.updatedAt 直接比较 */
double wallMs() {
  return static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count());
}

std::string trim(const std::string& text) {
  size_t start = 0;
  size_t end = text.size();
  while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
  while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
  return text.substr(start, end - start);
}

std::string encodeUriComponent(const std::string& utf8) {
  std::string out;
  for (unsigned char c : utf8) {
    bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 c == '-' || c == '_' || c == '.' || c == '!' || c == '~' || c == '*' || c == '\'';
    if (plain) {
      out.push_back(static_cast<char>(c));
    } else {
      char buffer[4];
      std::snprintf(buffer, sizeof(buffer), "%%%02X", static_cast<unsigned int>(c));
      out += buffer;
    }
  }
  return out;
}

std::string lowerCopy(const std::string& text) {
  std::string out = text;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](char c) { return static_cast<char>(::tolower(c)); });
  return out;
}

std::string stripTrailingSlash(std::string text) {
  while (!text.empty() && text.back() == '/') text.pop_back();
  return text;
}

bool looksLikeHttpUrl(const std::string& text) {
  std::string lower = lowerCopy(text);
  if (lower.rfind("http://", 0) != 0 && lower.rfind("https://", 0) != 0) return false;
  return text.size() > 7 && text.find_first_of(" \t\r\n") == std::string::npos;
}

// WinHTTP 错误码 → 用户能看懂的说法（与 Electron 版文案保持一致）
std::string describeWinHttpError(DWORD code) {
  switch (code) {
    case ERROR_WINHTTP_TIMEOUT:
      return "连接超时：服务器地址不可达，或 8787 端口被防火墙 / 云安全组拦截";
    case ERROR_WINHTTP_CANNOT_CONNECT:
      return "服务器拒绝连接：该地址的 8787 端口没有服务在运行";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
      return "找不到服务器：请检查 IP 地址是否正确";
    case ERROR_WINHTTP_CONNECTION_ERROR:
    case ERROR_WINHTTP_SECURE_FAILURE:
      return "网络不可达：请检查服务器是否在线、端口是否放行";
    default: {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "无法连接服务器：WinHTTP 错误 %lu",
                    static_cast<unsigned long>(code));
      return buffer;
    }
  }
}

/* ----------------------------------------------------------- 连接复用
   以前每个请求都 WinHttpOpen → 连接 → TLS → 全关，健康检查 15 秒一轮时
   握手开销比请求本身还大。这里按线程缓存会话与连接：工作线程（推送 / 健康 /
   附件上传）长期复用同一条 keep-alive 连接，登录等一次性任务线程退出时由
   thread_local 析构自动关闭，不泄漏句柄。 */
struct ThreadHttp {
  HINTERNET session = nullptr;
  HINTERNET connection = nullptr;
  std::wstring host;
  INTERNET_PORT port = 0;

  ~ThreadHttp() {
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
  }
};

ThreadHttp& threadHttp() {
  thread_local ThreadHttp http;
  return http;
}

void dropConnection(ThreadHttp& http) {
  if (http.connection) {
    WinHttpCloseHandle(http.connection);
    http.connection = nullptr;
  }
  http.host.clear();
  http.port = 0;
}

HttpResult performRequest(const std::wstring& method, const std::wstring& url,
                          const std::vector<std::pair<std::wstring, std::wstring>>& headers,
                          const std::string* body, int timeoutMs) {
  HttpResult result;

  URL_COMPONENTS components{};
  components.dwStructSize = sizeof(components);
  components.dwHostNameLength = static_cast<DWORD>(-1);
  components.dwUrlPathLength = static_cast<DWORD>(-1);
  components.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components)) {
    result.error = describeWinHttpError(GetLastError());
    return result;
  }

  ThreadHttp& http = threadHttp();
  if (!http.session) {
    http.session = WinHttpOpen(L"StarPage/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!http.session) {
      result.error = describeWinHttpError(GetLastError());
      return result;
    }
    WinHttpSetTimeouts(http.session, 15000, 15000, 15000, 15000);
  }
  // 会话是本线程独占的，连接超时按本次调用的预算重设：健康检查 4 秒，
  // 不能沿用推送的 20 秒，否则离线时工作线程会被连接等待拖住
  WinHttpSetTimeouts(http.session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

  std::wstring host(components.lpszHostName, components.dwHostNameLength);
  INTERNET_PORT port = components.nPort;
  if (!http.connection || http.host != host || http.port != port) {
    dropConnection(http);
    http.connection = WinHttpConnect(http.session, host.c_str(), port, 0);
    if (!http.connection) {
      result.error = describeWinHttpError(GetLastError());
      return result;
    }
    http.host = host;
    http.port = port;
  }

  std::wstring path(components.lpszUrlPath, components.dwUrlPathLength);
  if (components.dwExtraInfoLength > 0) {
    path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
  }

  DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET request = WinHttpOpenRequest(http.connection, method.c_str(), path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!request) {
    result.error = describeWinHttpError(GetLastError());
    dropConnection(http);
    return result;
  }
  // 超时挂在请求句柄上，复用同一条连接也能按调用方要求调整
  WinHttpSetTimeouts(request, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

  for (const auto& header : headers) {
    std::wstring line = header.first + L": " + header.second;
    WinHttpAddRequestHeaders(request, line.c_str(), static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
  }

  std::string payload = body ? *body : std::string();
  BOOL sent = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 payload.empty() ? WINHTTP_NO_REQUEST_DATA : payload.data(),
                                 static_cast<DWORD>(payload.size()),
                                 static_cast<DWORD>(payload.size()), 0);
  if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
    result.error = describeWinHttpError(GetLastError());
    WinHttpCloseHandle(request);
    // 服务端把空闲连接关了 / 网络中断：丢掉这条连接，下次调用重新握手
    dropConnection(http);
    return result;
  }

  DWORD status = 0;
  DWORD statusSize = sizeof(status);
  if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                          WINHTTP_NO_HEADER_INDEX)) {
    result.status = static_cast<int>(status);
  }

  std::string data;
  while (true) {
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
    std::string chunk(available, '\0');
    DWORD read = 0;
    if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
    chunk.resize(read);
    data += chunk;
    if (data.size() > 32u * 1024u * 1024u) break;
  }
  result.body = data;

  WinHttpCloseHandle(request);  // 连接与会话留给本线程后续请求复用
  return result;
}

Json objOrEmpty(const Json* value) { return (value && value->isObject()) ? *value : Json(); }

}  // namespace

/* ------------------------------------------------------------ 配置与状态 */

Json App::configSnapshot() const {
  Json config = Json::object();
  std::lock_guard<std::mutex> lock(configMutex_);
  config.set("server", server_);
  config.set("account", account_);
  config.set("revision", revision_);
  config.set("pending", pending_);
  return config;
}

void App::updateConfig(const Json& patch) {
  Json config = Json::object();
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    if (patch.has("server")) server_ = patch.strAt("server");
    if (patch.has("account")) account_ = patch.strAt("account");
    if (patch.has("revision")) revision_ = patch.numAt("revision", revision_);
    if (patch.has("pending")) pending_ = patch.boolAt("pending", pending_);
    if (patch.has("lastSync")) lastSyncAt_ = patch.numAt("lastSync", lastSyncAt_);
    config.set("server", server_);
    config.set("account", account_);
    config.set("revision", revision_);
    config.set("pending", pending_);
    config.set("lastSync", lastSyncAt_);
  }
  {
    std::lock_guard<std::mutex> lock(configFileMutex_);
    qy::ensureDir(dataDir_);
    qy::writeTextFile(configFile(), config.dump(2));
  }
}

Json App::cloudStatus() const {
  Json status = Json::object();
  std::lock_guard<std::mutex> lock(configMutex_);
  status.set("loggedIn", !account_.empty());
  status.set("account", account_);
  status.set("server", server_);
  status.set("online", online_);
  status.set("pending", pending_);
  status.set("revision", revision_);
  return status;
}

Json App::authState() { return cloudStatus(); }

/* ---------------------------------------------------------------- 请求封装 */

std::wstring App::serverUrl(const std::string& path,
                            const std::vector<std::pair<std::string, std::string>>& query) const {
  std::string base;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    base = server_.empty() ? "http://127.0.0.1:8787" : server_;
  }
  base = stripTrailingSlash(trim(base));
  std::string url = base + path;
  if (!query.empty()) {
    url += "?";
    for (size_t i = 0; i < query.size(); ++i) {
      if (i) url += "&";
      url += encodeUriComponent(query[i].first) + "=" + encodeUriComponent(query[i].second);
    }
  }
  return qy::toWide(url);
}

bool App::serverRequest(const std::wstring& method, const std::string& path,
                        const std::vector<std::pair<std::wstring, std::wstring>>& headers,
                        const std::string* body, int timeoutMs, HttpResult* out) const {
  HttpResult result = performRequest(method, serverUrl(path, {}), headers, body, timeoutMs);
  if (out) *out = result;
  return result.error.empty();
}

/* ---------------------------------------------------------------- 登录 */

Json App::login(const Json& payload) {
  Json result = Json::object();
  // 登录全过程都算换库窗口：期间到达的保存请求一律作废，避免旧账号内容写进新账号目录
  switching_.store(true);
  struct SwitchReset {
    std::atomic<bool>* flag;
    ~SwitchReset() { flag->store(false); }
  } switchReset{&switching_};

  std::string accountArg = trim(payload.strAt("account"));
  std::string serverArg = stripTrailingSlash(trim(payload.strAt("server")));
  if (serverArg.empty()) serverArg = "http://127.0.0.1:8787";
  if (!looksLikeHttpUrl(serverArg)) {
    result.set("ok", false);
    result.set("message", "服务器地址需以 http:// 或 https:// 开头");
    return result;
  }
  if (accountArg.empty()) {
    result.set("ok", false);
    result.set("message", "请填写账号");
    return result;
  }

  // 切换账号前先取当前（通常是未登录 _local）的本地数据，用于首次登录时把本机内容推上去
  Json localBefore = readStoreFile();
  std::string prevAccount;
  std::string prevServer;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    prevAccount = account_;
    prevServer = server_;
  }

  Json loginBody = Json::object();
  loginBody.set("account", accountArg);
  std::string loginText = loginBody.dump(0);
  HttpResult res = performRequest(L"POST", qy::toWide(serverArg + "/api/login"), {}, &loginText,
                                  10000);
  if (!res.error.empty()) {
    result.set("ok", false);
    result.set("message", res.error);
    return result;
  }
  Json data = Json::parse(res.body);
  if (!data.isObject() || !data.boolAt("ok", false)) {
    result.set("ok", false);
    result.set("message", data.isObject() ? data.strAt("message", "登录失败，请检查服务器地址")
                                          : "登录失败，请检查服务器地址");
    return result;
  }

  // 换库窗口：账号一改，storeFile()/attachDir() 指向新账号目录；此时若有保存线程插进来，
  // 旧账号的笔记就会被写进新账号文件。整个换库过程独占 saveMutex_。
  std::lock_guard<std::recursive_mutex> switchLock(saveMutex_);
  std::string logged = data.strAt("account", accountArg);
  Json patch = Json::object();
  patch.set("server", serverArg);
  patch.set("account", logged);
  patch.set("revision", data.numAt("revision", 1));
  patch.set("pending", false);
  updateConfig(patch);
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    online_ = true;
  }
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    pushDueAt_ = 0;
  }

  Json store = objOrEmpty(data.find("store"));
  const Json* notes = store.find("notes");
  bool emptyServerStore = !notes || !notes->isArray() || notes->items().empty();

  // 只有「首次登录」或「同一账号换服务器」才把本机数据推到空库；
  // 换账号（尤其是换到另一台服务器的别人账号）不应把上一个账号的笔记带过去
  bool canSeed = prevAccount.empty() || (prevAccount == logged && prevServer != serverArg);
  bool seeded = false;
  const Json* localNotes = localBefore.find("notes");
  if (canSeed && emptyServerStore && localNotes && !localNotes->items().empty()) {
    Json pushResult;
    if (pushStore(true, &pushResult)) {
      store = localBefore;
      seeded = true;
    }
  }
  if (!store.isObject()) store = localBefore;

  // 换账号 / 换服务器：旧账号留在内存里的落盘缓存（noteTexts_ 等）和待推送队列（含删除墓碑）
  // 全部作废。否则会出现：新账号里内容相同的笔记被 skip 不写文件，重启后静默丢笔记；
  // 或者把旧账号待删除的 id 推到新账号里去。
  resetStoreMemory();
  clearPushState();

  Json normalized = normalizeStore(store);
  std::string writeError;
  if (!writeStoreFile(normalized, &writeError)) {
    result.set("ok", false);
    result.set("message", writeError);
    return result;
  }
  // 登录本身不是「本机改动」：写盘时被标脏的全部笔记不该触发一次回推
  clearPushState();
  setSettingsMirror(*normalized.find("settings"));
  // 登录成功即视为完成一次同步：之后收到的远端删除，只对「这次之前」的内容生效
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    lastSyncAt_ = wallMs();
  }
  Json syncPatch = Json::object();
  syncPatch.set("lastSync", lastSyncAt_);
  updateConfig(syncPatch);

  // 首次入库时，把旧本地附件一并搬进该账号目录并排进上传队列
  if (seeded) {
    std::wstring legacy = qy::joinPath(qy::joinPath(dataDir_, L"attachments"), L"_local");
    std::wstring target = attachDir();
    for (const auto& path : qy::listFiles(legacy)) {
      std::string name = qy::toUtf8(qy::fileName(path));
      if (!isSafeAttachName(name)) continue;
      std::wstring dst = qy::joinPath(target, qy::toWide(name));
      if (!qy::fileExists(dst)) CopyFileW(path.c_str(), dst.c_str(), FALSE);
      std::vector<unsigned char> bytes;
      if (!qy::readFileBytes(dst, &bytes)) continue;
      // 也走队列，别让「首次登录」被几十张图的上传卡住；不设 16 张的小上限，避免后面的图被静默丢下
      {
        std::lock_guard<std::mutex> lock(uploadMutex_);
        if (uploadQueue_.size() < 512) {
          uploadQueue_.push_back(PendingUpload{name, std::move(bytes), 0, 0.0});
        } else {
          qy::appendLog(logsDir(), "cloud", "upload queue full (512), skipped seed: " + name);
        }
      }
    }
    workerSignal_.notify_all();
  }

  // 附件补下不在这里同步跑：图片多时会把「进入星页」拖住几十秒，
  // 交给工作线程后台拉，登录先返回界面。
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    attachmentsDue_ = true;
  }
  workerSignal_.notify_all();

  result.set("ok", true);
  result.set("store", normalized);
  result.set("account", logged);
  result.set("server", serverArg);
  result.set("status", cloudStatus());
  result.set("attachBase", qy::toUtf8(attachBaseUrl()));
  if (statusCallback_) statusCallback_();
  return result;
}

Json App::logout() {
  // 登出也按「换库窗口」处理：独占 saveMutex_，期间到达的保存一律作废
  switching_.store(true);
  struct SwitchReset {
    std::atomic<bool>* flag;
    ~SwitchReset() { flag->store(false); }
  } switchReset{&switching_};
  std::lock_guard<std::recursive_mutex> switchLock(saveMutex_);
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    pushDueAt_ = 0;
  }
  // 旧账号的内存缓存与待推送队列（含删除墓碑）不能留给下一个账号
  clearPushState();
  resetStoreMemory();
  Json patch = Json::object();
  patch.set("account", "");
  patch.set("revision", 0.0);
  patch.set("pending", false);
  updateConfig(patch);
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    online_ = false;
  }
  if (statusCallback_) statusCallback_();
  Json result = Json::object();
  result.set("ok", true);
  return result;
}

/* ---------------------------------------------------------------- 推送 */

namespace {
Json findNote(const Json& notes, const std::string& id) {
  if (!notes.isArray()) return Json();
  for (const auto& note : notes.items()) {
    if (note.isObject() && note.strAt("id") == id) return note;
  }
  return Json();
}

void backupRemote(const std::wstring& dataDir, const std::string& account, const Json& remote,
                  double revision) {
  std::wstring dir = qy::joinPath(dataDir, L"conflicts");
  qy::ensureDir(dir);
  char suffix[64];
  std::snprintf(suffix, sizeof(suffix), "-%lld-r%.0f", static_cast<long long>(std::time(nullptr)),
                revision);
  std::wstring file =
      qy::joinPath(dir, qy::toWide(encodeUriComponent(account) + suffix + ".json"));
  qy::writeTextFile(file, remote.dump(2));
  qy::appendLog(qy::joinPath(dataDir, L"logs"), "cloud", "conflict backup: " + qy::toUtf8(file));
}
}  // namespace

/**
 * 增量推送：只提交本机改动过的笔记 + 删除名单 + 元信息，服务端按 id 合并。
 * force（用户点「立即同步」）仍走整库 PUT /api/store，语义和一键覆盖保持一致。
 */
bool App::pushStore(bool force, Json* result) {
  std::string account;
  std::string server;
  double baseRevision = 0;
  bool wasPending = false;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
    server = server_;
    baseRevision = revision_;
    wasPending = pending_;
    if (account.empty()) {
      if (result) {
        Json failure = Json::object();
        failure.set("ok", false);
        failure.set("message", "尚未登录账号");
        *result = failure;
      }
      return false;
    }
    if (pushing_) {
      if (result) {
        Json busy = Json::object();
        busy.set("ok", false);
        busy.set("busy", true);
        *result = busy;
      }
      return false;
    }
    pushing_ = true;
  }

  Json store = readStoreFile();
  Json notesAll = store.find("notes") ? *store.find("notes") : Json::array();

  // 本次要推的增量
  Json changedNotes = Json::array();
  Json deletedIds = Json::array();
  bool metaDirty = false;
  {
    std::lock_guard<std::mutex> lock(pushMutex_);
    metaDirty = pushMetaDirty_;
    for (const auto& id : pushDirty_) {
      Json note = findNote(notesAll, id);
      if (note.isObject()) changedNotes.push(note);
    }
    for (const auto& id : pushDeleted_) deletedIds.push(id);
  }

  bool empty = changedNotes.items().empty() && deletedIds.items().empty() && !metaDirty;
  bool useFull = force;
  // 上次退出前没来得及推完（pending 为真、但内存里的差异队列已随进程消失）：
  // 别清 pending，也别用整库 PUT（那是覆盖，会把服务器上本机没有的笔记冲掉），
  // 改成把所有本机笔记按增量接口补推一次，服务端按 id 合并。
  if (empty && wasPending) {
    for (const auto& note : notesAll.items()) {
      if (note.isObject() && !note.strAt("id").empty()) changedNotes.push(note);
    }
    metaDirty = true;
    empty = changedNotes.items().empty();
  }
  if (empty && !useFull) {
    // 没有任何待推送改动：不要为了省事把整库再传一遍
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      online_ = true;
      pending_ = false;
      pushing_ = false;
      lastSyncAt_ = wallMs();
    }
    Json patch = Json::object();
    patch.set("pending", false);
    patch.set("lastSync", lastSyncAt_);
    updateConfig(patch);
    if (result) {
      Json ok = Json::object();
      ok.set("ok", true);
      ok.set("unchanged", true);
      *result = ok;
    }
    return true;
  }

  Json body = Json::object();
  body.set("baseRevision", baseRevision);
  body.set("force", force);

  if (useFull) {
    body.set("store", store);
  } else {
    Json meta = Json::object();
    for (const char* key : {"activeId", "mode", "theme", "glow", "themeBg", "settings", "view"}) {
      const Json* value = store.find(key);
      if (value) meta.set(std::string(key), *value);
    }
    body.set("notes", changedNotes);
    body.set("deleted", deletedIds);
    body.set("meta", meta);
  }

  // 正文里仍在引用的图片名单：服务器据此删掉已从笔记中移除的旧图
  Json attachments = Json::array();
  std::set<std::string> refs = referencedAttachments(notesAll);
  for (const auto& name : refs) attachments.push(name);
  body.set("attachments", attachments);

  std::string text = body.dump(0);
  // 以「发出前」的保存序号为基准：请求在路上时用户又改了，回来就不能清队列
  unsigned long long saveSeqBefore = uiSaves_.load();
  std::wstring endpoint =
      qy::toWide(stripTrailingSlash(server) + (useFull ? "/api/store" : "/api/notes"));
  HttpResult res = performRequest(L"PUT", endpoint, {{L"X-Account", qy::toWide(account)}}, &text,
                                  20000);
  Json response = Json::parse(res.body);

  // 服务器还是老版本（没有 /api/notes）：整库 PUT 兜底，保证老服务端也能用
  if (!useFull && (res.status == 404 || res.status == 405)) {
    qy::appendLog(logsDir(), "cloud", "server lacks /api/notes, fallback to /api/store");
    Json fallback = Json::object();
    fallback.set("store", store);
    fallback.set("baseRevision", baseRevision);
    fallback.set("force", false);
    fallback.set("attachments", attachments);
    std::string fullText = fallback.dump(0);
    res = performRequest(L"PUT", qy::toWide(stripTrailingSlash(server) + "/api/store"),
                         {{L"X-Account", qy::toWide(account)}}, &fullText, 20000);
    response = Json::parse(res.body);
    useFull = true;
  }

  // 请求在路上时账号被切换 / 登出：这份响应属于旧账号，不能写进新账号的版本号和推送队列
  if (switching_.load() || !accountStill(account)) {
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      pushing_ = false;
    }
    if (result) {
      Json aborted = Json::object();
      aborted.set("ok", false);
      aborted.set("aborted", true);
      aborted.set("message", "账号已切换，本次同步已作废");
      *result = aborted;
    }
    return false;
  }

  bool retry = false;
  bool ok = false;

  if (!res.error.empty()) {
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      online_ = false;
      pending_ = true;
    }
    Json patch = Json::object();
    patch.set("pending", true);
    updateConfig(patch);
    if (result) {
      Json failure = Json::object();
      failure.set("ok", false);
      failure.set("message", res.error);
      *result = failure;
    }
  } else if (res.status == 409) {
    // 服务端版本更新：拉全量按 updatedAt 合并（本机较新的笔记保留并重新入队），
    // 远端库另存一份到 data\conflicts 便于人工核对
    std::string mergeError;
    std::set<std::string> localWon;
    bool merged = mergeRemote(&mergeError, &localWon);
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      online_ = true;
      pending_ = true;
      revision_ = response.numAt("revision", revision_);
    }
    Json patch = Json::object();
    patch.set("pending", true);
    patch.set("revision", response.numAt("revision", 0));
    updateConfig(patch);

    if (merged) {
      {
        std::lock_guard<std::mutex> lock(pushMutex_);
        pushDirty_.clear();
        pushDeleted_.clear();
        pushMetaDirty_ = true;
        for (const auto& id : localWon) pushDirty_.insert(id);
      }
      retry = true;  // 以服务端新版本为基准再推一次
    }
    qy::appendLog(logsDir(), "cloud",
                  merged ? "conflict merged" : ("conflict merge failed: " + mergeError));
    if (result) {
      Json conflict = Json::object();
      conflict.set("ok", false);
      conflict.set("conflict", true);
      conflict.set("merged", merged);
      *result = conflict;
    }
  } else if (!response.isObject() || !response.boolAt("ok", false)) {
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      online_ = true;
      pending_ = true;
    }
    Json patch = Json::object();
    patch.set("pending", true);
    updateConfig(patch);
    if (result) {
      Json failure = Json::object();
      failure.set("ok", false);
      failure.set("message", response.isObject()
                                 ? response.strAt("message", "服务器拒绝了这次保存")
                                 : "服务器拒绝了这次保存");
      *result = failure;
    }
  } else {
    double newRevision = 0;
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      online_ = true;
      pending_ = false;
      revision_ = response.numAt("revision", revision_ + 1);
      newRevision = revision_;
      lastSyncAt_ = wallMs();
    }
    Json patch = Json::object();
    patch.set("pending", false);
    patch.set("revision", newRevision);
    patch.set("lastSync", lastSyncAt_);
    updateConfig(patch);

    // 推送期间若又发生了保存，就不要清空队列，下次再推（服务端按 id 合并，重复推无害）
    if (uiSaves_.load() == saveSeqBefore) {
      std::lock_guard<std::mutex> lock(pushMutex_);
      for (const auto& note : changedNotes.items()) {
        std::string id = note.strAt("id");
        if (!id.empty()) pushDirty_.erase(id);
      }
      for (const auto& id : deletedIds.items()) {
        if (id.isString()) pushDeleted_.erase(id.str());
      }
      if (!useFull) pushMetaDirty_ = false;
    }
    ok = true;
    if (result) {
      Json success = Json::object();
      success.set("ok", true);
      success.set("revision", response.numAt("revision", 0));
      success.set("notes", static_cast<double>(changedNotes.items().size()));
      *result = success;
    }
  }

  {
    std::lock_guard<std::mutex> lock(configMutex_);
    pushing_ = false;
  }
  if (retry) schedulePush(600);
  return ok;
}

/** 拉取服务器整库，按 updatedAt 做笔记级合并，写回本地并更新版本号 */
bool App::mergeRemote(std::string* error, std::set<std::string>* localWon) {
  std::string account;
  std::string server;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
    server = server_;
  }
  if (account.empty()) {
    if (error) *error = "尚未登录账号";
    return false;
  }

  HttpResult res = performRequest(L"GET", serverUrl("/api/store", {}),
                                  {{L"X-Account", qy::toWide(account)}}, nullptr, 15000);
  Json data = Json::parse(res.body);
  if (!res.error.empty() || !data.isObject() || !data.boolAt("ok", false)) {
    if (error) *error = res.error.empty() ? "读取服务器版本失败" : res.error;
    return false;
  }
  if (switching_.load() || !accountStill(account)) {
    if (error) *error = "账号已切换";
    return false;
  }
  double remoteRevision = data.numAt("revision", 0);
  Json remote = objOrEmpty(data.find("store"));
  backupRemote(dataDir_, account, remote, remoteRevision);

  Json local = readStoreFile();
  Json localNotes = local.find("notes") ? *local.find("notes") : Json::array();
  Json remoteNotes = remote.find("notes") ? *remote.find("notes") : Json::array();

  std::map<std::string, Json> byId;
  for (const auto& note : remoteNotes.items()) {
    std::string id = note.strAt("id");
    if (!id.empty()) byId[id] = note;
  }

  std::set<std::string> seen;
  Json merged = Json::array();
  int kept = 0;
  int taken = 0;
  for (const auto& note : localNotes.items()) {
    std::string id = note.strAt("id");
    if (id.empty()) continue;
    seen.insert(id);
    auto it = byId.find(id);
    if (it == byId.end()) {
      // 远端已没有这条：本机在最近一次同步后改过才留下（并回推），否则视为远端删除
      if (lastSyncAt_ > 0 && note.numAt("updatedAt", 0) > lastSyncAt_) {
        merged.push(note);
        if (localWon) localWon->insert(id);
        ++kept;
      }
      continue;
    }
    if (note.numAt("updatedAt", 0) > it->second.numAt("updatedAt", 0)) {
      merged.push(note);
      if (localWon) localWon->insert(id);
      ++kept;
    } else {
      merged.push(it->second);
      ++taken;
    }
  }
  for (const auto& entry : byId) {
    if (seen.count(entry.first)) continue;
    merged.push(entry.second);
    ++taken;
  }

  Json next = local;
  next.set("notes", merged);
  std::string writeError;
  // 落盘前再确认一次：合并期间账号没被切走（写进别的账号目录比丢一次合并严重得多）
  if (switching_.load() || !accountStill(account)) {
    if (error) *error = "账号已切换";
    return false;
  }
  if (!writeStoreFile(next, &writeError)) {
    if (error) *error = writeError;
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(configMutex_);
    revision_ = remoteRevision;
    online_ = true;
    lastSyncAt_ = wallMs();
  }
  Json patch = Json::object();
  patch.set("revision", remoteRevision);
  patch.set("lastSync", lastSyncAt_);
  updateConfig(patch);
  qy::appendLog(logsDir(), "cloud",
                "merge done: local-won=" + std::to_string(kept) +
                    " remote-won=" + std::to_string(taken));
  return true;
}

/** 拉取自本机版本以来变化的笔记 / 删除名单并写回本地（健康检查里调用） */
bool App::pullIncremental() {
  std::string account;
  std::string server;
  double since = 0;
  bool busy = false;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
    server = server_;
    since = revision_;
    busy = pending_ || pushing_ || switching_.load();
  }
  if (account.empty() || busy) return false;
  // 刚落盘 / 正在打字时先不覆盖，避免和本机保存交叉
  if (static_cast<double>(GetTickCount64()) - lastSaveAt_ < 3000) return false;
  unsigned long long saveSeqBefore = uiSaves_.load();

  char sinceText[32];
  std::snprintf(sinceText, sizeof(sinceText), "%.0f", since);
  HttpResult res = performRequest(
      L"GET", serverUrl("/api/notes", {{"since", sinceText}}),
      {{L"X-Account", qy::toWide(account)}}, nullptr, 10000);
  Json data = Json::parse(res.body);
  if (!res.error.empty() || !data.isObject() || !data.boolAt("ok", false)) return false;
  // 请求在路上的时候切了账号：这批数据属于旧账号，不能合并进新账号的库
  if (switching_.load() || !accountStill(account)) return false;

  double serverRevision = data.numAt("revision", since);
  const Json* incoming = data.find("notes");
  const Json* removed = data.find("deleted");
  const Json* metaIn = data.find("meta");
  bool hasNotes = incoming && incoming->isArray() && !incoming->items().empty();
  bool hasDeleted = removed && removed->isArray() && !removed->items().empty();
  bool hasMeta = metaIn && metaIn->isObject();

  if (!hasNotes && !hasDeleted && !hasMeta) {
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      revision_ = serverRevision;
      online_ = true;
      lastSyncAt_ = wallMs();
    }
    Json patch = Json::object();
    patch.set("revision", serverRevision);
    patch.set("lastSync", lastSyncAt_);
    updateConfig(patch);
    return true;
  }

  Json store = readStoreFile();
  Json localNotes = store.find("notes") ? *store.find("notes") : Json::array();

  std::set<std::string> drop;
  if (hasDeleted) {
    for (const auto& id : removed->items()) {
      if (id.isString()) drop.insert(id.str());
    }
  }

  std::map<std::string, Json> byId;
  if (hasNotes) {
    for (const auto& note : incoming->items()) {
      std::string id = note.strAt("id");
      if (!id.empty()) byId[id] = note;
    }
  }

  Json merged = Json::array();
  std::set<std::string> seen;
  std::set<std::string> resurrected;  // 远端删了、但本机更新过的笔记：保留并回推
  for (const auto& note : localNotes.items()) {
    std::string id = note.strAt("id");
    if (id.empty()) continue;
    if (drop.count(id)) {
      // 远端删除只删「上次同步之前」的内容。这条笔记若在最近一次成功同步之后
      // 又被编辑过，说明本机版本比那次删除更新，直接删掉就丢了用户刚写的东西。
      if (lastSyncAt_ > 0 && note.numAt("updatedAt", 0) > lastSyncAt_) {
        seen.insert(id);
        merged.push(note);
        resurrected.insert(id);
      }
      continue;
    }
    seen.insert(id);
    auto it = byId.find(id);
    merged.push(it == byId.end() ? note : it->second);
  }
  for (const auto& entry : byId) {
    if (seen.count(entry.first)) continue;
    merged.push(entry.second);
  }

  Json next = store;
  next.set("notes", merged);

  // 远端元信息：合并外观类设置（主题 / 光晕 / 偏好设置），本机设备级字段保留；
  // 当前选中、视图筛选、编辑模式属于各设备自己的界面状态，不跟着远端跳
  if (hasMeta) {
    static const char* kDeviceLocal[] = {"quickKey", "closeToTray", "tray", "quickNoteFocus",
                                         "natOpacity", "winAlpha", "material"};
    std::string theme = metaIn->strAt("theme");
    if (isValidTheme(theme) && next.strAt("theme") != theme) {
      next.set("theme", theme);
      next.set("themeBg", themeBackground(theme));
    }
    bool localGlow = next.boolAt("glow", true);
    bool remoteGlow = metaIn->find("glow") ? metaIn->find("glow")->boolean(localGlow) : localGlow;
    if (remoteGlow != localGlow) next.set("glow", remoteGlow);
    const Json* remoteSettings = metaIn->find("settings");
    if (remoteSettings && remoteSettings->isObject()) {
      Json localSettings = objOrEmpty(next.find("settings"));
      Json mergedSettings = Json::object();
      for (const auto& member : remoteSettings->members()) mergedSettings.set(member.first, member.second);
      for (const char* key : kDeviceLocal) {
        const Json* value = localSettings.find(key);
        if (value) mergedSettings.set(key, *value);
      }
      if (mergedSettings.dump(0) != localSettings.dump(0)) next.set("settings", mergedSettings);
    }
  }

  // 落盘前再确认一次账号没被切走
  if (switching_.load() || !accountStill(account)) return false;
  std::string writeError;
  if (!writeStoreFile(next, &writeError)) {
    qy::appendLog(logsDir(), "cloud", "pull write failed: " + writeError);
    return false;
  }

  if (hasMeta) {
    const Json* settings = next.find("settings");
    if (settings) setSettingsMirror(*settings);
  }

  // 拉取期间用户又编辑过（saveStore 递增）：这次的本地改动还在队列里，
  // 不能清空，否则它只留在本地、永远不会推到服务器。
  bool quiet = uiSaves_.load() == saveSeqBefore;
  if (quiet) {
    std::lock_guard<std::mutex> lock(pushMutex_);
    pushDirty_.clear();  // 这些内容本来就在服务器上，不必回推
    pushDeleted_.clear();
    pushMetaDirty_ = false;
  }
  // 被「远端删除」误伤过的本地新内容：重新入队推回服务器，等于把那条笔记复活
  if (!resurrected.empty()) {
    std::lock_guard<std::mutex> lock(pushMutex_);
    for (const auto& id : resurrected) pushDirty_.insert(id);
  }
  bool needPush = !quiet || !resurrected.empty();
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    revision_ = serverRevision;
    online_ = true;
    pending_ = needPush;
    lastSyncAt_ = wallMs();
  }
  Json patch = Json::object();
  patch.set("revision", serverRevision);
  patch.set("pending", needPush);
  patch.set("lastSync", lastSyncAt_);
  updateConfig(patch);
  if (needPush) schedulePush(900);

  if (!resurrected.empty()) {
    qy::appendLog(logsDir(), "cloud",
                  "pull: kept local edits of remotely deleted notes=" +
                      std::to_string(resurrected.size()));
  }
  qy::appendLog(logsDir(), "cloud",
                "pull: notes=" + std::to_string(byId.size()) +
                    " deleted=" + std::to_string(drop.size()));
  if (storeChangedCallback_) storeChangedCallback_();
  if (statusCallback_) statusCallback_();
  return true;
}

Json App::syncNow() {
  Json result = Json::object();
  Json pushed;
  bool ok = pushStore(true, &pushed);
  if (pushed.isObject()) {
    for (const auto& member : pushed.members()) result.set(member.first, member.second);
  }
  if (!ok) result.set("ok", false);
  result.set("status", cloudStatus());
  if (statusCallback_) statusCallback_();
  return result;
}

void App::healthTick(bool force) {
  (void)force;
  std::string account;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
  }
  if (account.empty()) return;

  HttpResult res = performRequest(L"GET", serverUrl("/api/health", {}), {}, nullptr, 4000);
  Json data = Json::parse(res.body);
  bool online = res.error.empty() && data.isObject() && data.boolAt("ok", false);
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    online_ = online;
  }
  // 网络恢复后自动补传离线期间的改动（含删除笔记），不用等用户再编辑一次
  bool shouldPush = false;
  bool shouldPull = false;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    shouldPush = online && !account_.empty() && pending_ && !pushing_ && !switching_.load();
    shouldPull = online && !account_.empty() && !pending_ && !pushing_ && !switching_.load();
  }
  if (shouldPush) {
    Json result;
    pushStore(false, &result);
  } else if (shouldPull) {
    // 本机没有待推送内容时，顺带把别的设备改动拉下来
    pullIncremental();
  }
}

/* ---------------------------------------------------------------- 附件 */

bool App::uploadAttachment(const std::string& name, const std::vector<unsigned char>& bytes) {
  std::string account;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
  }
  if (account.empty()) return false;

  std::wstring url = serverUrl("/api/attachment", {{"account", account}, {"name", name}});
  std::string payload(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  HttpResult res = performRequest(
      L"POST", url,
      {{L"Content-Type", L"application/octet-stream"}, {L"X-Account", qy::toWide(account)}},
      &payload, 15000);
  if (res.error.empty() && res.ok()) return true;
  // 上传失败：账号已经切走就不要再改新账号的 pending 状态
  if (!accountStill(account)) return false;
  {
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      pending_ = true;
    }
    Json patch = Json::object();
    patch.set("pending", true);
    updateConfig(patch);
    if (statusCallback_) statusCallback_();
  }
  return false;
}

void App::pullAttachments() {
  std::string account;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
  }
  if (account.empty()) return;

  HttpResult list =
      performRequest(L"GET", serverUrl("/api/attachments", {{"account", account}}),
                     {{L"X-Account", qy::toWide(account)}}, nullptr, 15000);
  if (!list.error.empty()) return;
  if (switching_.load() || !accountStill(account)) return;
  Json data = Json::parse(list.body);
  if (!data.isObject() || !data.boolAt("ok", false)) return;
  const Json* names = data.find("names");
  if (!names || !names->isArray()) return;

  std::wstring dir = attachDir();
  for (const auto& item : names->items()) {
    if (!item.isString()) continue;
    std::string name = item.str();
    if (!isSafeAttachName(name)) continue;
    std::wstring file = qy::joinPath(dir, qy::toWide(name));
    if (qy::fileExists(file)) continue;
    if (switching_.load() || !accountStill(account)) return;

    HttpResult bytes = performRequest(
        L"GET", serverUrl("/api/attachment", {{"account", account}, {"name", name}}),
        {{L"X-Account", qy::toWide(account)}}, nullptr, 30000);
    if (!bytes.error.empty() || !bytes.ok() || bytes.body.empty()) continue;
    std::wstring temp = file + L".tmp";
    if (qy::writeTextFile(temp, bytes.body)) {
      MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
  }
}

}  // namespace sp
