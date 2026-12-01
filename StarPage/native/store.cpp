// 数据层：路径、store 读写、附件管理、设置镜像。
#include "starpage.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>

#include "util.h"

#pragma GCC diagnostic ignored "-Wcast-function-type"

namespace sp {

const wchar_t* const kAppName = L"星页";
const wchar_t* const kWindowClass = L"StarPageNativeWindow";
const wchar_t* const kPageHost = L"app.starpage.local";
const wchar_t* const kAttachHost = L"attach.starpage.local";

namespace {

struct ThemeDef {
  const char* id;
  const char* appearance;
  const char* bg;
};

const ThemeDef kThemes[] = {
    {"dark", "dark", "#14161c"},      {"white", "light", "#eef1f6"},
    {"blue", "light", "#e6f1ff"},     {"pink", "light", "#fdeef5"},
    {"mint", "light", "#d9f5e8"},     {"lavender", "light", "#e8e2ff"},
    {"sand", "light", "#faf0e2"},     {"graphite", "dark", "#1e222a"},
};

const ThemeDef* findTheme(const std::string& id) {
  for (const auto& theme : kThemes) {
    if (id == theme.id) return &theme;
  }
  return nullptr;
}

const char* kDefaultQuickKey = "Control+Alt+N";
const int kMaxAttachBytes = 8 * 1024 * 1024;
const size_t kMaxTags = 8;
const size_t kMaxTagLen = 16;

struct MimeExt {
  const char* mime;
  const char* ext;
};

const MimeExt kMimeExts[] = {
    {"image/png", ".png"},   {"image/jpeg", ".jpg"}, {"image/gif", ".gif"},
    {"image/webp", ".webp"}, {"image/bmp", ".bmp"},  {"image/svg+xml", ".svg"},
};

const char* extForMime(const std::string& mime) {
  for (const auto& item : kMimeExts) {
    if (mime == item.mime) return item.ext;
  }
  return nullptr;
}

int systemBuildNumber() {
  // GetVersionEx 在带清单的进程里会说谎，这里直接问 ntdll 的 RtlGetVersion
  typedef LONG(WINAPI * RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
  static int cached = -1;
  if (cached >= 0) return cached;
  cached = 0;
  auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  if (!rtlGetVersion) return cached;
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  if (rtlGetVersion(&info) == 0) cached = static_cast<int>(info.dwBuildNumber);
  return cached;
}

std::string materialName() { return systemBuildNumber() >= 22000 ? "mica" : "none"; }

// --------------------------------------------------------------- 小工具

std::string trim(const std::string& text) {
  size_t start = 0;
  size_t end = text.size();
  while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' ||
                         text[start] == '\n')) {
    ++start;
  }
  while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' ||
                         text[end - 1] == '\n')) {
    --end;
  }
  return text.substr(start, end - start);
}

std::string base36(double value) {
  unsigned long long number = value > 0 ? static_cast<unsigned long long>(value) : 0;
  if (number == 0) return "0";
  std::string out;
  while (number) {
    int digit = static_cast<int>(number % 36);
    out.insert(out.begin(), static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10));
    number /= 36;
  }
  return out;
}

std::string randomTail(int length) {
  static const char* alphabet = "abcdefghijklmnopqrstuvwxyz0123456789";
  static unsigned int seed = 0;
  if (seed == 0) seed = static_cast<unsigned int>(GetTickCount64() ^ GetCurrentProcessId());
  std::string out;
  for (int i = 0; i < length; ++i) {
    seed = seed * 1103515245u + 12345u;
    out.push_back(alphabet[(seed >> 8) % 36]);
  }
  return out;
}

// 与 JS encodeURIComponent 保持一致：只保留 A-Za-z0-9 与 -_.!~*'()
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

bool decodeBase64(const std::string& text, std::vector<unsigned char>* out) {
  out->clear();
  out->reserve(text.size() / 4 * 3);
  int val = 0;
  int bits = 0;
  for (char raw : text) {
    int c;
    if (raw >= 'A' && raw <= 'Z') c = raw - 'A';
    else if (raw >= 'a' && raw <= 'z') c = raw - 'a' + 26;
    else if (raw >= '0' && raw <= '9') c = raw - '0' + 52;
    else if (raw == '+' || raw == '-') c = 62;
    else if (raw == '/' || raw == '_') c = 63;
    else if (raw == '=' || raw == '\n' || raw == '\r' || raw == ' ') continue;
    else return false;
    val = (val << 6) | c;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back(static_cast<unsigned char>((val >> bits) & 0xFF));
    }
  }
  return true;
}

std::string safeAttachName(const std::string& raw, const std::string& mime) {
  const char* ext = extForMime(mime);
  std::string extension = ext ? ext : ".png";
  std::string base = raw;
  size_t dot = base.find_last_of('.');
  if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
  std::string cleaned;
  for (char c : base) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.';
    if (ok) cleaned.push_back(c);
  }
  if (cleaned.size() > 40) cleaned.resize(40);
  std::string prefix = cleaned.empty() ? "img_" : cleaned + "_";
  return prefix + base36(static_cast<double>(std::time(nullptr))) + randomTail(4) + extension;
}

std::vector<std::string> cleanTags(const Json* raw) {
  std::vector<std::string> out;
  if (!raw || !raw->isArray()) return out;
  for (const auto& item : raw->items()) {
    if (!item.isString()) continue;
    std::string tag = trim(item.str());
    if (!tag.empty() && tag[0] == '#') tag = trim(tag.substr(1));
    if (tag.size() > kMaxTagLen) tag.resize(kMaxTagLen);
    if (tag.empty()) continue;
    if (std::find(out.begin(), out.end(), tag) != out.end()) continue;
    out.push_back(tag);
    if (out.size() >= kMaxTags) break;
  }
  return out;
}

std::string oneOf(const std::string& value, const std::vector<std::string>& allowed,
                  const std::string& fallback) {
  for (const auto& item : allowed) {
    if (item == value) return value;
  }
  return fallback;
}

double clampNumber(const Json* value, double min, double max, double fallback) {
  if (!value || !value->isNumber()) return fallback;
  double number = value->num();
  if (!(number == number)) return fallback;  // NaN
  if (number < min) return min;
  if (number > max) return max;
  return number;
}

Json defaultSettings() {
  Json settings = Json::object();
  settings.set("winAlpha", 1.0);
  settings.set("natOpacity", 1.0);
  settings.setNull("accent");
  settings.set("followSystem", false);
  Json byApp = Json::object();
  byApp.set("dark", "dark");
  byApp.set("light", "white");
  settings.set("themeByAppearance", byApp);
  settings.set("glowDrift", true);
  settings.set("glowPreset", "default");
  settings.set("typewriter", false);
  settings.set("quickKey", kDefaultQuickKey);
  settings.set("quickNoteFocus", true);
  settings.set("closeToTray", false);
  settings.set("tray", false);
  return settings;
}

Json defaultView() {
  Json view = Json::object();
  view.set("filter", "all");
  view.setNull("tag");
  view.set("sortBy", "updated");
  view.set("sortDir", "desc");
  return view;
}

Json defaultStore() {
  Json store = Json::object();
  store.set("notes", Json::array());
  store.setNull("activeId");
  store.set("mode", "split");
  store.set("theme", "dark");
  store.set("glow", true);
  store.set("themeBg", themeBackground("dark"));
  store.set("settings", defaultSettings());
  store.set("view", defaultView());
  return store;
}

Json normalizeSettings(const Json* raw) {
  Json def = defaultSettings();
  Json out = Json::object();
  const Json* src = (raw && raw->isObject()) ? raw : nullptr;

  out.set("material", materialName());
  out.set("winAlpha", clampNumber(src ? src->find("winAlpha") : nullptr, 0.55, 1, 1));
  out.set("natOpacity", clampNumber(src ? src->find("natOpacity") : nullptr, 0.5, 1, 1));

  const Json* accent = src ? src->find("accent") : nullptr;
  if (accent && accent->isString()) {
    std::string text = accent->str();
    bool ok = text.size() == 7 && text[0] == '#';
    for (size_t i = 1; ok && i < text.size(); ++i) {
      ok = (text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f') ||
           (text[i] >= 'A' && text[i] <= 'F');
    }
    if (ok) {
      std::transform(text.begin(), text.end(), text.begin(),
                     [](char c) { return static_cast<char>(::tolower(c)); });
      out.set("accent", text);
    } else {
      out.setNull("accent");
    }
  } else {
    out.setNull("accent");
  }

  out.set("followSystem", src ? src->boolAt("followSystem", false) : false);

  Json byApp = Json::object();
  const Json* rawByApp = src ? src->find("themeByAppearance") : nullptr;
  std::string darkTheme = rawByApp && rawByApp->isObject() ? rawByApp->strAt("dark") : "dark";
  std::string lightTheme = rawByApp && rawByApp->isObject() ? rawByApp->strAt("light") : "white";
  byApp.set("dark", isValidTheme(darkTheme) && themeAppearance(darkTheme) == std::string("dark")
                        ? darkTheme
                        : "dark");
  byApp.set("light", isValidTheme(lightTheme) && themeAppearance(lightTheme) == std::string("light")
                         ? lightTheme
                         : "white");
  out.set("themeByAppearance", byApp);

  out.set("glowDrift", src ? src->boolAt("glowDrift", true) : true);
  out.set("glowPreset", oneOf(src ? src->strAt("glowPreset") : std::string(), {"default", "sunset",
                                                                               "aqua", "dream"},
                              "default"));
  out.set("typewriter", src ? src->boolAt("typewriter", false) : false);
  std::string quickKey = src ? trim(src->strAt("quickKey")) : std::string();
  if (quickKey.empty()) quickKey = kDefaultQuickKey;
  if (quickKey.size() > 48) quickKey.resize(48);
  out.set("quickKey", quickKey);
  out.set("quickNoteFocus", src ? src->boolAt("quickNoteFocus", true) : true);
  out.set("closeToTray", src ? src->boolAt("closeToTray", false) : false);
  out.set("tray", src ? src->boolAt("tray", false) : false);
  return out;
}

Json normalizeNote(const Json* note, double now) {
  Json out = Json::object();
  std::string id = note ? note->strAt("id") : std::string();
  if (id.empty()) id = "n_" + base36(now) + randomTail(5);
  out.set("id", id);
  out.set("title", note ? note->strAt("title") : std::string());
  out.set("content", note ? note->strAt("content") : std::string());
  double created = note ? note->numAt("createdAt", now) : now;
  double updated = note ? note->numAt("updatedAt", now) : now;
  out.set("createdAt", created > 0 ? created : now);
  out.set("updatedAt", updated > 0 ? updated : now);
  Json tags = Json::array();
  for (const auto& tag : cleanTags(note ? note->find("tags") : nullptr)) tags.push(tag);
  out.set("tags", tags);
  out.set("pinned", note ? note->boolAt("pinned", false) : false);
  out.set("starred", note ? note->boolAt("starred", false) : false);
  out.set("archived", note ? note->boolAt("archived", false) : false);
  return out;
}

}  // namespace

/* ----------------------------------------------------- 对外的小工具函数 */

bool isSafeAttachName(const std::string& name) {
  if (name.empty() || name.size() > 128) return false;
  if (name.find("..") != std::string::npos) return false;
  for (char c : name) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.';
    if (!ok) return false;
  }
  return true;
}

std::set<std::string> referencedAttachments(const Json& notes) {
  std::set<std::string> refs;
  if (!notes.isArray()) return refs;
  for (const auto& note : notes.items()) {
    std::string text = note.strAt("content");
    size_t pos = 0;
    while ((pos = text.find("](", pos)) != std::string::npos) {
      pos += 2;
      size_t end = text.find(')', pos);
      if (end == std::string::npos) break;
      std::string target = trim(text.substr(pos, end - pos));
      pos = end;
      if (target.empty()) continue;
      std::string lower = target;
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](char c) { return static_cast<char>(::tolower(c)); });
      if (lower.rfind("http:", 0) == 0 || lower.rfind("https:", 0) == 0 ||
          lower.rfind("data:", 0) == 0 || lower.rfind("file:", 0) == 0 ||
          lower.rfind("blob:", 0) == 0) {
        continue;
      }
      size_t slash = target.find_last_of('/');
      std::string name = slash == std::string::npos ? target : target.substr(slash + 1);
      std::string decoded;
      for (size_t i = 0; i < name.size(); ++i) {
        if (name[i] == '%' && i + 2 < name.size()) {
          auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
          };
          int hi = hex(name[i + 1]);
          int lo = hex(name[i + 2]);
          if (hi >= 0 && lo >= 0) {
            decoded.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
            continue;
          }
        }
        decoded.push_back(name[i]);
      }
      if (isSafeAttachName(decoded)) refs.insert(decoded);
    }
  }
  return refs;
}

Json normalizeStore(const Json& payload) {
  double now = static_cast<double>(std::time(nullptr)) * 1000;

  Json out = Json::object();
  Json notes = Json::array();
  const Json* rawNotes = payload.find("notes");
  if (rawNotes && rawNotes->isArray()) {
    for (const auto& note : rawNotes->items()) {
      if (!note.isObject()) continue;
      notes.push(normalizeNote(&note, now));
    }
  }
  out.set("notes", notes);

  const Json* active = payload.find("activeId");
  if (active && active->isString() && !active->str().empty()) {
    out.set("activeId", active->str());
  } else {
    out.setNull("activeId");
  }
  out.set("mode", oneOf(payload.strAt("mode"), {"edit", "split", "preview"}, "split"));
  std::string theme = isValidTheme(payload.strAt("theme")) ? payload.strAt("theme") : "dark";
  out.set("theme", theme);
  const Json* glow = payload.find("glow");
  out.set("glow", glow ? glow->boolean(true) : true);
  out.set("themeBg", themeBackground(theme));
  out.set("settings", normalizeSettings(payload.find("settings")));

  const Json* rawView = payload.find("view");
  std::string filter = oneOf(rawView ? rawView->strAt("filter") : std::string(),
                             {"all", "pinned", "starred", "archived", "tag"}, "all");
  Json view = Json::object();
  view.set("filter", filter);
  std::string tag = rawView ? rawView->strAt("tag") : std::string();
  if (filter == "tag" && !tag.empty()) {
    if (tag.size() > kMaxTagLen) tag.resize(kMaxTagLen);
    view.set("tag", tag);
  } else {
    view.setNull("tag");
  }
  view.set("sortBy", oneOf(rawView ? rawView->strAt("sortBy") : std::string(),
                           {"updated", "created", "title", "size"}, "updated"));
  view.set("sortDir", rawView && rawView->strAt("sortDir") == "asc" ? "asc" : "desc");
  out.set("view", view);
  return out;
}

/* --------------------------------------------------------------- 主题映射 */

const char* themeAppearance(const std::string& id) {
  const ThemeDef* theme = findTheme(id);
  return theme ? theme->appearance : "dark";
}

const char* themeBackground(const std::string& id) {
  const ThemeDef* theme = findTheme(id);
  return theme ? theme->bg : "#14161c";
}

bool isValidTheme(const std::string& id) { return findTheme(id) != nullptr; }

/* ----------------------------------------------------------------- App */

App::App() = default;

App::~App() { shutdown(); }

std::wstring App::pageDir() const { return qy::joinPath(appRoot_, L"src"); }

std::wstring App::logsDir() const { return qy::joinPath(dataDir_, L"logs"); }

std::wstring App::attachDir() const {
  std::lock_guard<std::mutex> lock(configMutex_);
  std::string key = account_.empty() ? "_local" : encodeUriComponent(account_);
  std::wstring dir = qy::joinPath(qy::joinPath(dataDir_, L"attachments"), qy::toWide(key));
  qy::ensureDir(dir);
  return dir;
}

std::wstring App::attachBaseUrl() const {
  return std::wstring(L"https://") + kAttachHost + L"/";
}

std::wstring App::attachPathFor(const std::string& name) const {
  if (!isSafeAttachName(name)) return std::wstring();
  return qy::joinPath(attachDir(), qy::toWide(name));
}

std::string App::accountKey() const {
  std::lock_guard<std::mutex> lock(configMutex_);
  return account_.empty() ? "_local" : encodeUriComponent(account_);
}

std::wstring App::storeFile() const {
  std::string key = accountKey();
  return qy::joinPath(qy::joinPath(dataDir_, L"data"), qy::toWide(key + ".json"));
}

std::wstring App::configFile() const { return qy::joinPath(dataDir_, L"config.json"); }

bool App::init(std::wstring* error) {
  appRoot_ = qy::parentDir(qy::exeDir());
  dataDir_ = qy::joinPath(qy::appDataDir(), L"StarPage");
  qy::ensureDir(dataDir_);
  qy::ensureDir(qy::joinPath(dataDir_, L"data"));
  qy::ensureDir(logsDir());

  // 新版 C++ 宿主与 Electron 版共用同一份数据目录，直接读 config 恢复登录态
  Json config = qy::Json::parse(qy::readTextFile(configFile()));
  if (config.isObject()) {
    std::lock_guard<std::mutex> lock(configMutex_);
    server_ = config.strAt("server", "http://127.0.0.1:8787");
    account_ = config.strAt("account");
    revision_ = config.numAt("revision", 0);
    pending_ = config.boolAt("pending", false);
  } else {
    std::lock_guard<std::mutex> lock(configMutex_);
    server_ = "http://127.0.0.1:8787";
  }

  Json store = readStoreFile();
  setSettingsMirror(store.find("settings") ? *store.find("settings") : Json::object());

  healthDueAt_ = 0;
  worker_ = std::thread([this]() { workerLoop(); });
  (void)error;
  return true;
}

void App::shutdown() {
  if (stopping_) return;
  stopping_ = true;
  workerSignal_.notify_all();
  if (worker_.joinable()) worker_.join();
}

Json App::readStoreFile() {
  std::lock_guard<std::mutex> lock(storeMutex_);
  Json parsed = qy::Json::parse(qy::readTextFile(storeFile()));
  if (parsed.isObject() && parsed.find("notes") && parsed.find("notes")->isArray()) return parsed;
  return defaultStore();
}

bool writeBytesFile(const std::wstring& path, const std::vector<unsigned char>& bytes) {
  qy::ensureDir(qy::parentDir(path));
  std::wstring temp = path + L".tmp";
  {
    std::ofstream stream(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    if (!bytes.empty()) {
      stream.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
    if (!stream) return false;
  }
  if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(temp.c_str());
    return false;
  }
  return true;
}

bool App::writeStoreFile(const Json& data, std::string* error) {
  std::lock_guard<std::mutex> lock(storeMutex_);
  std::wstring file = storeFile();
  qy::ensureDir(qy::parentDir(file));
  if (!qy::writeTextFile(file, data.dump(2))) {
    if (error) *error = "写入失败：磁盘不可写或空间不足";
    return false;
  }
  return true;
}

Json App::loadStore() { return readStoreFile(); }

Json App::saveStore(const Json& payload) {
  Json result = Json::object();
  Json data = normalizeStore(payload);
  std::string error;
  if (!writeStoreFile(data, &error)) {
    qy::appendLog(logsDir(), "store", "write failed: " + error);
    result.set("ok", false);
    result.set("message", error);
    return result;
  }
  setSettingsMirror(*data.find("settings"));
  pruneLocalOrphans(data);
  schedulePush(900);
  result.set("ok", true);
  result.set("at", static_cast<double>(std::time(nullptr)) * 1000);
  result.set("cloud", cloudStatus());
  return result;
}

std::string App::initialTheme() {
  Json store = readStoreFile();
  std::string theme = store.strAt("theme", "dark");
  return isValidTheme(theme) ? theme : "dark";
}

bool App::initialGlow() {
  Json store = readStoreFile();
  const Json* glow = store.find("glow");
  return glow ? glow->boolean(true) : true;
}

Json App::settingsMirror() {
  std::lock_guard<std::mutex> lock(settingsMutex_);
  return settingsMirror_.isObject() ? settingsMirror_ : defaultSettings();
}

void App::setSettingsMirror(const Json& settings) {
  Json normalized = normalizeSettings(&settings);
  std::lock_guard<std::mutex> lock(settingsMutex_);
  settingsMirror_ = normalized;
}

/* ------------------------------------------------------------- 附件 */

Json App::attachSave(const Json& payload) {
  Json result = Json::object();
  std::string mime = payload.strAt("mime");
  if (!extForMime(mime)) {
    result.set("ok", false);
    result.set("message", "不支持的图片格式：" + (mime.empty() ? std::string("未知") : mime));
    return result;
  }
  std::vector<unsigned char> bytes;
  if (!decodeBase64(payload.strAt("bytes"), &bytes) || bytes.empty()) {
    result.set("ok", false);
    result.set("message", "图片内容为空");
    return result;
  }
  if (bytes.size() > static_cast<size_t>(kMaxAttachBytes)) {
    result.set("ok", false);
    result.set("message", "图片超过 8MB 限制");
    return result;
  }

  std::string name = safeAttachName(payload.strAt("name"), mime);
  std::wstring file = attachPathFor(name);
  if (!writeBytesFile(file, bytes)) {
    result.set("ok", false);
    result.set("message", "图片写入失败：附件目录不可写");
    return result;
  }

  // 登录状态下异步上传，失败不阻塞编辑（图片先本地可用）
  std::thread([this, name, bytes]() { uploadAttachment(name, bytes); }).detach();

  result.set("ok", true);
  result.set("name", name);
  result.set("rel", name);
  result.set("url", qy::toUtf8(attachBaseUrl()) + name);
  result.set("size", static_cast<double>(bytes.size()));
  return result;
}

Json App::attachBase() {
  Json result = Json::object();
  result.set("ok", true);
  result.set("baseUrl", qy::toUtf8(attachBaseUrl()));
  result.set("dir", qy::toUtf8(attachDir()));
  return result;
}

Json App::attachOpenFolder() {
  Json result = Json::object();
  std::wstring error;
  qy::shellOpen(attachDir(), &error);
  result.set("ok", true);
  return result;
}

Json App::attachListOrphans() {
  Json result = Json::object();
  Json store = readStoreFile();
  std::set<std::string> refs = referencedAttachments(*store.find("notes"));
  std::wstring dir = attachDir();
  Json orphans = Json::array();
  double total = 0;
  for (const auto& path : qy::listFiles(dir)) {
    std::string name = qy::toUtf8(qy::fileName(path));
    if (!isSafeAttachName(name) || refs.count(name)) continue;
    double size = static_cast<double>(qy::fileSize(path));
    Json item = Json::object();
    item.set("name", name);
    item.set("size", size);
    orphans.push(item);
    total += size;
  }
  result.set("ok", true);
  result.set("orphans", orphans);
  result.set("totalBytes", total);
  return result;
}

Json App::attachPrune(const Json& payload) {
  Json result = Json::object();
  int removed = 0;
  double bytes = 0;
  std::wstring dir = attachDir();
  const Json* names = payload.find("names");
  if (names && names->isArray()) {
    for (const auto& item : names->items()) {
      if (!item.isString()) continue;
      std::wstring file = attachPathFor(item.str());
      if (file.empty() || !qy::fileExists(file)) continue;
      bytes += static_cast<double>(qy::fileSize(file));
      DeleteFileW(file.c_str());
      ++removed;
    }
  }
  result.set("ok", true);
  result.set("removed", removed);
  result.set("bytes", bytes);
  return result;
}

void App::pruneLocalOrphans(const Json& store) {
  std::wstring dir = attachDir();
  std::set<std::string> refs =
      referencedAttachments(store.find("notes") ? *store.find("notes") : Json());

  FILETIME nowFile{};
  GetSystemTimeAsFileTime(&nowFile);
  ULARGE_INTEGER nowStamp;
  nowStamp.LowPart = nowFile.dwLowDateTime;
  nowStamp.HighPart = nowFile.dwHighDateTime;

  for (const auto& path : qy::listFiles(dir)) {
    std::string name = qy::toUtf8(qy::fileName(path));
    if (!isSafeAttachName(name) || refs.count(name)) continue;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) continue;
    ULARGE_INTEGER stamp;
    stamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    stamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    // 刚落盘不到 5 秒的文件先跳过，避免和「先存图片、再把引用写进正文」的瞬间抢时间
    if (nowStamp.QuadPart - stamp.QuadPart < 5ULL * 1000ULL * 10000ULL) continue;
    DeleteFileW(path.c_str());
  }
}

/* --------------------------------------------------------- 云端后台线程 */

void App::schedulePush(int delayMs) {
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    if (account_.empty()) return;
    if (pending_) return;  // 已经在等推送，不重复排期
    pending_ = true;
  }
  updateConfig(Json::object());
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    pushDueAt_ = static_cast<double>(GetTickCount64()) + delayMs;
  }
  workerSignal_.notify_all();
  if (statusCallback_) statusCallback_();
}

void App::requestHealthCheck() {
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    healthDueAt_ = 0;
  }
  workerSignal_.notify_all();
}

void App::workerLoop() {
  while (!stopping_) {
    {
      std::unique_lock<std::mutex> lock(workerMutex_);
      workerSignal_.wait_for(lock, std::chrono::milliseconds(500));
    }
    if (stopping_) break;

    double now = static_cast<double>(GetTickCount64());

    bool needPush = false;
    {
      std::lock_guard<std::mutex> lock(configMutex_);
      if (!account_.empty() && pending_ && !pushing_ && pushDueAt_ > 0 && now >= pushDueAt_) {
        needPush = true;
        pushDueAt_ = 0;
      }
    }
    if (needPush) {
      Json result;
      if (pushStore(false, &result) && statusCallback_) statusCallback_();
    }

    bool healthDue = false;
    {
      std::lock_guard<std::mutex> lock(workerMutex_);
      healthDue = healthDueAt_ == 0 || now >= healthDueAt_;
      if (healthDue) healthDueAt_ = now + 15000;
    }
    if (healthDue) {
      bool hasAccount = false;
      {
        std::lock_guard<std::mutex> lock(configMutex_);
        hasAccount = !account_.empty();
      }
      if (hasAccount) {
        healthTick(false);
        if (statusCallback_) statusCallback_();
      }
    }
  }
}

}  // namespace sp
