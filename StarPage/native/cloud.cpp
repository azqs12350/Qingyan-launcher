// 云端同步：登录、拉取、推送、附件上传 / 补下，全部走 WinHTTP，不依赖第三方库。
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <set>

#include "starpage.h"
#include "util.h"

namespace sp {

namespace {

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

  HINTERNET session = WinHttpOpen(L"StarPage/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    result.error = describeWinHttpError(GetLastError());
    return result;
  }
  WinHttpSetTimeouts(session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

  std::wstring host(components.lpszHostName, components.dwHostNameLength);
  HINTERNET connection = WinHttpConnect(session, host.c_str(), components.nPort, 0);
  if (!connection) {
    result.error = describeWinHttpError(GetLastError());
    WinHttpCloseHandle(session);
    return result;
  }

  std::wstring path(components.lpszUrlPath, components.dwUrlPathLength);
  if (components.dwExtraInfoLength > 0) {
    path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
  }

  DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET request = WinHttpOpenRequest(connection, method.c_str(), path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!request) {
    result.error = describeWinHttpError(GetLastError());
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return result;
  }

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
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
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

  WinHttpCloseHandle(request);
  WinHttpCloseHandle(connection);
  WinHttpCloseHandle(session);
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
    config.set("server", server_);
    config.set("account", account_);
    config.set("revision", revision_);
    config.set("pending", pending_);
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

  Json normalized = normalizeStore(store);
  std::string writeError;
  if (!writeStoreFile(normalized, &writeError)) {
    result.set("ok", false);
    result.set("message", writeError);
    return result;
  }
  setSettingsMirror(*normalized.find("settings"));

  // 首次入库时，把旧本地附件一并搬进该账号目录并上传
  if (seeded) {
    std::wstring legacy = qy::joinPath(qy::joinPath(dataDir_, L"attachments"), L"_local");
    std::wstring target = attachDir();
    for (const auto& path : qy::listFiles(legacy)) {
      std::string name = qy::toUtf8(qy::fileName(path));
      if (!isSafeAttachName(name)) continue;
      std::wstring dst = qy::joinPath(target, qy::toWide(name));
      if (!qy::fileExists(dst)) CopyFileW(path.c_str(), dst.c_str(), FALSE);
      std::vector<unsigned char> bytes;
      if (qy::readFileBytes(dst, &bytes)) uploadAttachment(name, bytes);
    }
  }

  pullAttachments();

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
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    pushDueAt_ = 0;
  }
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

bool App::pushStore(bool force, Json* result) {
  std::string account;
  std::string server;
  double baseRevision = 0;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    account = account_;
    server = server_;
    baseRevision = revision_;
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
  Json body = Json::object();
  body.set("store", store);
  body.set("baseRevision", baseRevision);
  body.set("force", force);

  // 正文里仍在引用的图片名单：服务器据此删掉已从笔记中移除的旧图
  Json attachments = Json::array();
  const Json* notes = store.find("notes");
  std::set<std::string> refs = referencedAttachments(notes ? *notes : Json());
  for (const auto& name : refs) attachments.push(name);
  body.set("attachments", attachments);

  std::string text = body.dump(0);
  HttpResult res = performRequest(L"PUT", qy::toWide(stripTrailingSlash(server) + "/api/store"),
                                  {{L"X-Account", qy::toWide(account)}}, &text, 20000);
  Json response = Json::parse(res.body);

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
    if (result) {
      Json conflict = Json::object();
      conflict.set("ok", false);
      conflict.set("conflict", true);
      conflict.set("store", objOrEmpty(response.find("store")));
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
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      online_ = true;
      pending_ = false;
      revision_ = response.numAt("revision", revision_ + 1);
    }
    Json patch = Json::object();
    patch.set("pending", false);
    patch.set("revision", response.numAt("revision", 0));
    updateConfig(patch);
    ok = true;
    if (result) {
      Json success = Json::object();
      success.set("ok", true);
      success.set("revision", response.numAt("revision", 0));
      *result = success;
    }
  }

  {
    std::lock_guard<std::mutex> lock(configMutex_);
    pushing_ = false;
  }
  return ok;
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
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    shouldPush = online && !account_.empty() && pending_ && !pushing_;
  }
  if (shouldPush) {
    Json result;
    pushStore(false, &result);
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
      &payload, 30000);
  if (!res.error.empty() || !res.ok()) {
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      pending_ = true;
    }
    Json patch = Json::object();
    patch.set("pending", true);
    updateConfig(patch);
    if (statusCallback_) statusCallback_();
    return false;
  }
  return true;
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
