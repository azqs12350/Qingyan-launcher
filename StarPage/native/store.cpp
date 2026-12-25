// 数据层：路径、store 读写、附件管理、设置镜像。
#include "starpage.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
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
  // 整库保存 / 增量保存 / 登录写盘可能在不同线程里同时规范化笔记，种子必须加锁
  static std::mutex seedMutex;
  std::lock_guard<std::mutex> lock(seedMutex);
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

/* ------------------------------------------------------- 每日快照
   每次覆写库文件前先确认「今天的快照」存在，同一天只留第一份。
   保留最近 14 天 + 每月 1 号那份（最多 40 份），月快照能把回滚窗口拉到一年多。
   误删笔记 / 误改内容时可以直接从 snapshots 里捞回来。 */
std::wstring todayStamp() {
  SYSTEMTIME st{};
  GetLocalTime(&st);
  wchar_t buffer[16];
  swprintf(buffer, 16, L"%04d%02d%02d", static_cast<int>(st.wYear), static_cast<int>(st.wMonth),
           static_cast<int>(st.wDay));
  return buffer;
}

/** N 天前的日期戳，用来做字符串比较（YYYYMMDD 天然可比） */
std::wstring stampDaysAgo(int days) {
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER ticks{};
  ticks.LowPart = now.dwLowDateTime;
  ticks.HighPart = now.dwHighDateTime;
  ticks.QuadPart -= static_cast<ULONGLONG>(days) * 24ULL * 3600ULL * 10000000ULL;
  FILETIME past{};
  past.dwLowDateTime = ticks.LowPart;
  past.dwHighDateTime = ticks.HighPart;
  SYSTEMTIME st{};
  if (!FileTimeToSystemTime(&past, &st)) return L"00000000";
  wchar_t buffer[16];
  swprintf(buffer, 16, L"%04d%02d%02d", static_cast<int>(st.wYear), static_cast<int>(st.wMonth),
           static_cast<int>(st.wDay));
  return buffer;
}

void snapshotStore(const std::wstring& dataDir, const std::string& accountKey, const Json& store) {
  std::wstring dir = qy::joinPath(dataDir, L"snapshots");
  qy::ensureDir(dir);
  std::wstring prefix = qy::toWide(accountKey) + L"-";
  std::wstring target = qy::joinPath(dir, prefix + todayStamp() + L".json");
  if (!qy::fileExists(target)) {
    // 快照写「当天的整库」：分笔记落盘后，只有这里需要一次性拼完整份 JSON
    std::string text = store.dump(2);
    std::vector<unsigned char> bytes(text.begin(), text.end());
    std::wstring temp = target + L".tmp";
    {
      std::ofstream stream(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
      if (stream) {
        stream.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
      }
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      DeleteFileW(temp.c_str());
      qy::appendLog(qy::joinPath(dataDir, L"logs"), "store", "snapshot failed: " + qy::toUtf8(target));
    }
  }

  const int keepDays = 14;
  const int keepMax = 40;
  std::wstring cutoff = stampDaysAgo(keepDays - 1);
  std::vector<std::wstring> files;
  for (const auto& path : qy::listFiles(dir)) {
    std::string name = qy::toUtf8(qy::fileName(path));
    if (name.rfind(accountKey + "-", 0) == 0) files.push_back(path);
  }
  std::sort(files.begin(), files.end());
  // 先按月保留（1 号那份），再把 14 天窗口外的日快照删掉
  std::vector<std::wstring> kept;
  for (const auto& path : files) {
    std::wstring name = qy::fileName(path);
    size_t dash = name.rfind(L'-');
    std::wstring stamp = dash == std::wstring::npos ? L"" : name.substr(dash + 1, 8);
    bool monthStart = stamp.size() == 8 && stamp.substr(6) == L"01";
    if (stamp >= cutoff || monthStart) {
      kept.push_back(path);
    } else {
      DeleteFileW(path.c_str());
    }
  }
  while (static_cast<int>(kept.size()) > keepMax) {
    DeleteFileW(kept.front().c_str());
    kept.erase(kept.begin());
  }
}

/** 合法 id 不再要求「本身就是安全文件名」，只要长度和字符集干净即可（文件名会转义） */
bool validNoteId(const std::string& id) {
  if (id.empty() || id.size() > 200) return false;
  for (unsigned char c : id) {
    if (c < 0x20 || c == 0x7F) return false;
  }
  return true;
}

/* ------------------------------------------------- 笔记 id 到文件名
   笔记 id 以前直接当文件名，遇到 ':'、'/' 之类的 id 会被白名单静默丢掉（丢笔记）。
   这里把文件名做成「安全字符原样、其余用 ^ + 两位十六进制转义」的确定性映射：
   · 老数据里的 n_xxx 这类 id 不含特殊字符，映射结果和原文件名完全一致，不会被搬家
   · '^' 自身也转义，映射不会撞名
   · 极端长 id 退化成 FNV-1a 哈希，仍保持确定性（id 本身仍存在笔记 JSON 里） */
std::string encodedNoteName(const std::string& id) {
  bool escapeDots = id.find("..") != std::string::npos;
  std::string out;
  out.reserve(id.size() + 8);
  for (unsigned char c : id) {
    bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '-' || (c == '.' && !escapeDots);
    if (safe) {
      out.push_back(static_cast<char>(c));
    } else {
      static const char* hex = "0123456789abcdef";
      out.push_back('^');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0x0F]);
    }
  }
  if (out.size() > 120 || out.empty()) {
    unsigned long long hash = 1469598103934665603ULL;
    for (unsigned char c : id) {
      hash ^= c;
      hash *= 1099511628211ULL;
    }
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "h%016llx", hash);
    return buffer;
  }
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

/* ------------------------------------- 单文件 exe 的内嵌资源（页面 + Loader.dll） */

namespace {

bool readResourceBytes(const wchar_t* name, std::vector<unsigned char>* out) {
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC info = FindResourceW(module, name, RT_RCDATA);
  if (!info) return false;
  DWORD size = SizeofResource(module, info);
  const void* data = LockResource(LoadResource(module, info));
  if (!data || size == 0) return false;
  const unsigned char* begin = static_cast<const unsigned char*>(data);
  out->assign(begin, begin + size);
  return true;
}

uint16_t readPackU16(const std::vector<unsigned char>& bytes, size_t offset) {
  if (offset + 2 > bytes.size()) return 0;
  return static_cast<uint16_t>(bytes[offset]) |
         static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

uint32_t readPackU32(const std::vector<unsigned char>& bytes, size_t offset) {
  if (offset + 4 > bytes.size()) return 0;
  return static_cast<uint32_t>(bytes[offset]) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 3]) << 24);
}

bool writeBlobFile(const std::wstring& path, const unsigned char* data, size_t size) {
  std::filesystem::path target(path);
  std::filesystem::create_directories(target.parent_path());
  std::ofstream file(target, std::ios::binary | std::ios::trunc);
  if (!file) return false;
  if (size) file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
  file.close();
  return static_cast<bool>(file);
}

std::wstring& loaderPathSlot() {
  static std::wstring path;
  return path;
}

}  // namespace

std::wstring embeddedLoaderPath() { return loaderPathSlot(); }

/**
 * 解压内嵌资源到 %APPDATA%\StarPage\runtime\<资源指纹>\：
 *   page\            页面（src 目录打成的 page.pack）
 *   WebView2Loader.dll
 * 目录名带指纹，换版本不会串；解压完顺手删掉旧版本目录。
 * 开发态（exe 旁边有 src）走不到这里，返回 false 即可。
 */
bool App::unpackEmbedded() {
  std::vector<unsigned char> pack;
  if (!readResourceBytes(L"PAGEBIN", &pack)) return false;
  if (pack.size() < 11 || memcmp(pack.data(), "SPPACK1", 7) != 0) return false;

  const uint32_t count = readPackU32(pack, 7);
  uint64_t hash = 1469598103934665603ULL;
  for (unsigned char byte : pack) {
    hash ^= static_cast<uint64_t>(byte);
    hash *= 1099511628211ULL;
  }
  char versionText[24] = {0};
  snprintf(versionText, sizeof(versionText), "%016llx", static_cast<unsigned long long>(hash));

  std::wstring cacheRoot = qy::joinPath(qy::joinPath(dataDir_, L"runtime"), qy::toWide(versionText));
  std::wstring pageOut = qy::joinPath(cacheRoot, L"page");
  std::wstring dllOut = qy::joinPath(cacheRoot, L"WebView2Loader.dll");

  std::vector<unsigned char> loader;
  if (readResourceBytes(L"W2LOADER", &loader) && !loader.empty() && !qy::fileExists(dllOut)) {
    writeBlobFile(dllOut, loader.data(), loader.size());
  }
  if (qy::fileExists(dllOut)) loaderPathSlot() = dllOut;

  bool ready = qy::fileExists(qy::joinPath(pageOut, L"index.html"));
  if (!ready) {
    qy::removeTree(pageOut);
    size_t pos = 11;
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; ++i) {
      if (pos + 2 > pack.size()) { ok = false; break; }
      uint16_t pathLength = readPackU16(pack, pos);
      pos += 2;
      if (pos + pathLength + 4 > pack.size()) { ok = false; break; }
      std::wstring relative =
          qy::toWide(std::string(reinterpret_cast<const char*>(pack.data() + pos), pathLength));
      pos += pathLength;
      uint32_t size = readPackU32(pack, pos);
      pos += 4;
      if (pos + size > pack.size()) { ok = false; break; }
      std::wstring target = pageOut;
      size_t start = 0;
      while (true) {
        size_t slash = relative.find(L'/', start);
        std::wstring part = relative.substr(start, slash == std::wstring::npos ? std::wstring::npos
                                                                              : slash - start);
        if (!part.empty()) target = qy::joinPath(target, part);
        if (slash == std::wstring::npos) break;
        start = slash + 1;
      }
      ok = writeBlobFile(target, pack.data() + pos, size);
      pos += size;
    }
    ready = ok && qy::fileExists(qy::joinPath(pageOut, L"index.html"));
  }
  if (ready) runtimePage_ = pageOut;

  for (const std::wstring& old : qy::listSubDirectories(qy::joinPath(dataDir_, L"runtime"))) {
    if (qy::absolutePath(old) != qy::absolutePath(cacheRoot)) qy::removeTree(old);
  }
  return ready;
}

App::~App() { shutdown(); }

/**
 * 页面目录：默认是 exe 上一级的 src（源目录布局 StarPage\bin + StarPage\src）。
 * 也允许把 src 直接放在 exe 同级（便携包/别人只拷了 bin 的情况），谁先有 index.html 用谁。
 */
std::wstring App::pageDir() const {
  std::vector<std::wstring> candidates = {
      qy::joinPath(appRoot_, L"src"),
      qy::joinPath(qy::exeDir(), L"src"),
  };
  for (const auto& candidate : candidates) {
    if (qy::fileExists(qy::joinPath(candidate, L"index.html"))) return candidate;
  }
  // 单文件 exe：页面从内嵌资源解压到了 %APPDATA%\StarPage\runtime
  if (!runtimePage_.empty() && qy::fileExists(qy::joinPath(runtimePage_, L"index.html"))) {
    return runtimePage_;
  }
  return candidates.front();  // 都缺时返回默认位置，启动日志里会写明缺失
}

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
  // 便携 / 测试场景允许用环境变量指定数据目录，正式使用仍走 %APPDATA%\StarPage
  const wchar_t* dataOverride = _wgetenv(L"STARPAGE_DATA_DIR");
  dataDir_ = (dataOverride && *dataOverride) ? std::wstring(dataOverride)
                                             : qy::joinPath(qy::appDataDir(), L"StarPage");
  qy::ensureDir(dataDir_);
  qy::ensureDir(qy::joinPath(dataDir_, L"data"));
  qy::ensureDir(logsDir());
  unpackEmbedded();  // 单文件 exe：把内嵌的页面与 WebView2Loader.dll 解压出来（开发态无资源时直接跳过）

  // 新版 C++ 宿主与 Electron 版共用同一份数据目录，直接读 config 恢复登录态
  Json config = qy::Json::parse(qy::readTextFile(configFile()));
  if (config.isObject()) {
    std::lock_guard<std::mutex> lock(configMutex_);
    server_ = config.strAt("server", "http://127.0.0.1:8787");
    account_ = config.strAt("account");
    revision_ = config.numAt("revision", 0);
    pending_ = config.boolAt("pending", false);
    lastSyncAt_ = config.numAt("lastSync", 0);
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
  if (storeCacheValid_) return storeCache_;
  storeCache_ = composeStore();
  storeCacheValid_ = true;
  return storeCache_;
}

/* ------------------------------------------------- 增量落盘的路径与拼装 */

std::wstring App::notesDir() const {
  return qy::joinPath(qy::joinPath(dataDir_, L"notes"), qy::toWide(accountKey()));
}

std::wstring App::notePathFor(const std::string& id) const {
  return qy::joinPath(notesDir(), qy::toWide(encodedNoteName(id)));
}

/**
 * 索引文件（data\<账号>.json）只存元信息与笔记 id 顺序，正文在 data\notes\<账号>\<id>.json。
 * 读到旧版整库文件时原样返回，第一次保存会自动迁移成分笔记结构。
 */
Json App::composeStore() {
  std::string raw = qy::readTextFile(storeFile());
  Json index = Json::parse(raw);
  noteTexts_.clear();
  indexText_.clear();

  const Json* legacyNotes = index.isObject() ? index.find("notes") : nullptr;
  bool legacy = legacyNotes && legacyNotes->isArray() && index.strAt("format") != "notes-v1";
  if (legacy) return index;  // 旧整库格式，交给保存时迁移

  Json store = defaultStore();
  Json notes = Json::array();
  if (index.isObject() && index.strAt("format") == "notes-v1") {
    indexText_ = raw;
    std::wstring dir = notesDir();
    const Json* ids = index.find("noteIds");
    if (ids && ids->isArray()) {
      for (const auto& value : ids->items()) {
        std::string id = value.isString() ? value.str() : std::string();
        if (!validNoteId(id)) continue;
        std::wstring path = notePathFor(id);
        if (!qy::fileExists(path)) {
          // 旧版本直接拿 id 当文件名，读不到编码名时再认一次原始名
          std::wstring legacy = qy::joinPath(dir, qy::toWide(id));
          if (qy::fileExists(legacy)) path = legacy;
        }
        std::string text = qy::readTextFile(path);
        Json note = Json::parse(text);
        if (!note.isObject()) continue;
        noteTexts_[id] = text;
        notes.push(note);
      }
    }
    for (const char* key : {"activeId", "mode", "theme", "glow", "themeBg", "settings", "view"}) {
      const Json* value = index.find(key);
      if (value) store.set(std::string(key), *value);
    }
  }
  store.set("notes", notes);
  return store;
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

/**
 * 增量落盘：
 *   · 只重写内容变过的笔记文件，没动过的原样留在磁盘上
 *   · 消失的笔记删掉对应文件，并记入待同步的删除名单
 *   · 索引（元信息 + id 顺序）只在真正变化时写一次
 */
bool App::writeStoreFile(const Json& data, std::string* error, const std::set<std::string>* dirtyOnly,
                         const std::set<std::string>* removedHint) {
  // 所有落盘路径（增量保存 / 整库保存 / 登录换库 / 冲突合并）都在这里串行化，
  // 避免两条路径同时读缓存、互相覆盖，甚至把旧账号的笔记写进新账号目录
  std::lock_guard<std::recursive_mutex> saveLock(saveMutex_);
  std::lock_guard<std::mutex> lock(storeMutex_);
  std::wstring file = storeFile();
  qy::ensureDir(qy::parentDir(file));
  qy::ensureDir(notesDir());

  // 覆写前留每日快照，误删/误改可以从 data\snapshots 回滚
  snapshotStore(dataDir_, accountKey(), data);

  const Json* notesPtr = data.find("notes");
  Json notes = (notesPtr && notesPtr->isArray()) ? *notesPtr : Json::array();

  std::set<std::string> keep;
  std::set<std::string> changed;
  std::set<std::string> removed;

  for (const auto& note : notes.items()) {
    std::string id = note.strAt("id");
    if (!validNoteId(id)) continue;
    keep.insert(id);

    bool force = dirtyOnly && dirtyOnly->count(id);
    std::string text;
    if (!force) {
      if (dirtyOnly) continue;  // 增量保存：没点名的笔记一律认为没变，省掉整库 dump 比对
      text = note.dump(0);
      auto cached = noteTexts_.find(id);
      if (cached != noteTexts_.end() && cached->second == text) continue;
    } else {
      text = note.dump(0);
    }

    std::vector<unsigned char> bytes(text.begin(), text.end());
    std::wstring path = notePathFor(id);
    if (!writeBytesFile(path, bytes)) {
      if (error) *error = "写入失败：磁盘不可写或空间不足";
      return false;
    }
    // 旧版可能用的原始 id 文件名，写完新名后顺手清掉，别留双份
    std::wstring legacy = qy::joinPath(notesDir(), qy::toWide(id));
    if (legacy != path && qy::fileExists(legacy)) DeleteFileW(legacy.c_str());

    noteTexts_[id] = text;
    changed.insert(id);
  }

  if (removedHint) {
    for (const auto& id : *removedHint) {
      if (keep.count(id)) continue;
      DeleteFileW(notePathFor(id).c_str());
      removed.insert(id);
      noteTexts_.erase(id);
    }
  } else {
    for (auto it = noteTexts_.begin(); it != noteTexts_.end();) {
      if (keep.count(it->first)) {
        ++it;
        continue;
      }
      DeleteFileW(notePathFor(it->first).c_str());
      removed.insert(it->first);
      it = noteTexts_.erase(it);
    }
  }

  Json index = Json::object();
  index.set("format", "notes-v1");
  Json ids = Json::array();
  for (const auto& note : notes.items()) {
    std::string id = note.strAt("id");
    if (validNoteId(id)) ids.push(id);
  }
  index.set("noteIds", ids);
  for (const char* key : {"activeId", "mode", "theme", "glow", "themeBg", "settings", "view"}) {
    const Json* value = data.find(key);
    if (value) index.set(std::string(key), *value);
  }
  std::string indexText = index.dump(2);
  bool indexChanged = indexText != indexText_;
  if (indexChanged) {
    std::vector<unsigned char> bytes(indexText.begin(), indexText.end());
    if (!writeBytesFile(file, bytes)) {
      if (error) *error = "写入失败：磁盘不可写或空间不足";
      return false;
    }
    indexText_ = indexText;
  }

  storeCache_ = data;
  storeCacheValid_ = true;
  lastSaveAt_ = static_cast<double>(GetTickCount64());

  {
    std::lock_guard<std::mutex> pushLock(pushMutex_);
    for (const auto& id : changed) pushDirty_.insert(id);
    for (const auto& id : removed) {
      pushDeleted_.insert(id);
      pushDirty_.erase(id);
    }
    pushMetaDirty_ = pushMetaDirty_ || indexChanged;
  }
  return true;
}

Json App::loadStore() { return readStoreFile(); }

void App::resetStoreMemory() {
  std::lock_guard<std::mutex> lock(storeMutex_);
  storeCache_ = Json::object();
  storeCacheValid_ = false;
  noteTexts_.clear();
  indexText_.clear();
}

void App::clearPushState() {
  std::lock_guard<std::mutex> lock(pushMutex_);
  pushDirty_.clear();
  pushDeleted_.clear();
  pushMetaDirty_ = false;
}

bool App::accountStill(const std::string& account) const {
  std::lock_guard<std::mutex> lock(configMutex_);
  return account_ == account;
}

Json App::saveStore(const Json& payload) {
  std::lock_guard<std::recursive_mutex> saveLock(saveMutex_);
  Json result = Json::object();
  Json data = normalizeStore(payload);
  // 登录换库进行中：这份数据可能还是上一个账号的界面状态，不能落到新账号目录
  std::string error;
  if (switching_.load()) {
    result.set("ok", false);
    result.set("stale", true);
    result.set("message", "账号切换中，本次保存已作废");
    return result;
  }
  if (!writeStoreFile(data, &error)) {
    qy::appendLog(logsDir(), "store", "write failed: " + error);
    result.set("ok", false);
    result.set("message", error);
    return result;
  }
  setSettingsMirror(*data.find("settings"));
  // 附件目录枚举不必跟着每次保存跑（打字停顿 450ms 就会存一次），5 分钟一次足够
  double now = static_cast<double>(GetTickCount64());
  if (now - lastPruneAt_ >= 5.0 * 60.0 * 1000.0) {
    lastPruneAt_ = now;
    pruneLocalOrphans(data);
  }
  // 只有真有改动才排推送：纯空保存（启动/关闭各一次）不该把 pending 置真，
  // 否则下次启动会误判「上次没推完」而把整库再推一遍。
  bool dirty = false;
  {
    std::lock_guard<std::mutex> pushLock(pushMutex_);
    dirty = !pushDirty_.empty() || !pushDeleted_.empty() || pushMetaDirty_;
  }
  if (dirty) schedulePush(900);
  uiSaves_.fetch_add(1);
  result.set("ok", true);
  result.set("at", static_cast<double>(std::time(nullptr)) * 1000);
  result.set("cloud", cloudStatus());
  return result;
}

/**
 * 增量保存：页面只发改过的笔记 + 当前顺序表，宿主在缓存上合并，
 * 只落盘这些笔记，不再把整库正文序列化一遍。
 * 合并前会校验「页面认为存在的笔记宿主都认识」，不认识的直接返回 needFull，
 * 由页面补一次整库保存，保证不会因为协议偏差丢笔记。
 */
Json App::saveDelta(const Json& payload) {
  std::lock_guard<std::recursive_mutex> saveLock(saveMutex_);
  Json result = Json::object();
  if (switching_.load()) {
    result.set("ok", false);
    result.set("stale", true);
    result.set("needFull", true);
    result.set("message", "账号切换中，本次保存已作废");
    return result;
  }
  const Json* idsPtr = payload.find("ids");
  if (!idsPtr || !idsPtr->isArray()) {
    result.set("ok", false);
    result.set("needFull", true);
    return result;
  }

  Json store;
  {
    std::lock_guard<std::mutex> lock(storeMutex_);
    if (!storeCacheValid_) {
      result.set("ok", false);
      result.set("needFull", true);
      return result;
    }
    store = storeCache_;
  }

  // 缓存里的现有笔记：用于没改动的笔记原样带回，也用于算出哪些被删了
  std::map<std::string, Json> existing;
  const Json* notesPtr = store.find("notes");
  if (notesPtr && notesPtr->isArray()) {
    for (const auto& note : notesPtr->items()) {
      std::string id = note.strAt("id");
      if (validNoteId(id)) existing[id] = note;
    }
  }

  double now = static_cast<double>(std::time(nullptr)) * 1000.0;
  std::map<std::string, Json> incoming;
  const Json* changed = payload.find("notes");
  if (changed && changed->isArray()) {
    for (const auto& note : changed->items()) {
      if (!note.isObject()) continue;
      std::string id = note.strAt("id");
      if (!validNoteId(id)) continue;
      incoming[id] = normalizeNote(&note, now);
    }
  }

  Json next = Json::array();
  std::set<std::string> keep;
  std::set<std::string> dirty;
  for (const auto& value : idsPtr->items()) {
    std::string id = value.isString() ? value.str() : std::string();
    if (!validNoteId(id) || keep.count(id)) continue;
    auto changedIt = incoming.find(id);
    if (changedIt != incoming.end()) {
      next.push(changedIt->second);
      dirty.insert(id);
    } else {
      auto existingIt = existing.find(id);
      if (existingIt == existing.end()) {
        // 页面认为这条笔记还在，宿主却没有：协议对不上，让页面整库重发
        result.set("ok", false);
        result.set("needFull", true);
        return result;
      }
      next.push(existingIt->second);
    }
    keep.insert(id);
  }

  // 只认页面显式声明的删除（payload.removed）。不能再按「缓存里有、页面 ids 里没有」反推删除：
  // 页面正在打字时会推迟远端改动的重载，别的设备刚新建的笔记这时只在宿主缓存里，
  // 反推会把它们当成已删除写进墓碑推给服务器，直接删掉别处的笔记。
  std::set<std::string> removed;
  const Json* removedPtr = payload.find("removed");
  if (removedPtr && removedPtr->isArray()) {
    for (const auto& value : removedPtr->items()) {
      std::string id = value.isString() ? value.str() : std::string();
      if (validNoteId(id) && !keep.count(id)) removed.insert(id);
    }
  }
  // 缓存里有、页面这次没列出的笔记：原样保留在库尾（不删、不改），等页面下次重载带上
  for (const auto& entry : existing) {
    if (keep.count(entry.first) || removed.count(entry.first)) continue;
    next.push(entry.second);
    keep.insert(entry.first);
  }

  store.set("notes", next);
  for (const char* key : {"activeId", "mode", "theme", "glow", "themeBg", "settings", "view"}) {
    const Json* value = payload.find(key);
    if (value) store.set(std::string(key), *value);
  }

  std::string error;
  if (!writeStoreFile(store, &error, &dirty, &removed)) {
    qy::appendLog(logsDir(), "store", "delta write failed: " + error);
    result.set("ok", false);
    result.set("message", error);
    return result;
  }
  const Json* settings = store.find("settings");
  if (settings) setSettingsMirror(*settings);

  double tick = static_cast<double>(GetTickCount64());
  if (tick - lastPruneAt_ >= 5.0 * 60.0 * 1000.0) {
    lastPruneAt_ = tick;
    pruneLocalOrphans(store);
  }
  bool hasDirty = false;
  {
    std::lock_guard<std::mutex> pushLock(pushMutex_);
    hasDirty = !pushDirty_.empty() || !pushDeleted_.empty() || pushMetaDirty_;
  }
  if (hasDirty) schedulePush(900);
  uiSaves_.fetch_add(1);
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
  double byteCount = static_cast<double>(bytes.size());

  // 登录状态下排进上传队列，失败不阻塞编辑（图片先本地可用）；
  // 上传由工作线程串行执行，退出时随 worker_ join 一起收尾，不再有游离线程。
  bool loggedIn = false;
  {
    std::lock_guard<std::mutex> lock(configMutex_);
    loggedIn = !account_.empty();
  }
  if (loggedIn) {
    bool queued = false;
    {
      std::lock_guard<std::mutex> lock(uploadMutex_);
      // 上限放宽到 512：以前 16 条以后直接静默丢弃，批量贴图时后面的图永远传不上去
      if (uploadQueue_.size() < 512) {
        uploadQueue_.push_back(PendingUpload{name, std::move(bytes), 0, 0.0});
        queued = true;
      }
    }
    if (!queued) qy::appendLog(logsDir(), "cloud", "upload queue full (512), dropped: " + name);
    workerSignal_.notify_all();
  }

  result.set("ok", true);
  result.set("name", name);
  result.set("rel", name);
  result.set("url", qy::toUtf8(attachBaseUrl()) + name);
  result.set("size", byteCount);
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
    // 只清理落盘超过 24 小时的孤儿图，给崩溃 / 撤销 / 临时删掉引用留足恢复窗口
    if (nowStamp.QuadPart - stamp.QuadPart < 24ULL * 60ULL * 60ULL * 10000ULL) continue;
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
      if (!switching_.load() && !account_.empty() && pending_ && !pushing_ && pushDueAt_ > 0 &&
          now >= pushDueAt_) {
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
      if (healthDue) healthDueAt_ = now + 45000;  // 15 秒太密，45 秒足够感知掉线
    }
    if (healthDue) {
      bool hasAccount = false;
      {
        std::lock_guard<std::mutex> lock(configMutex_);
        hasAccount = !account_.empty() && !switching_.load();
      }
      if (hasAccount) {
        healthTick(false);
        if (statusCallback_) statusCallback_();
      }
    }

    // 登录 / 换账号后补下附件，放到后台，别把登录请求一起拖住
    bool pullAttach = false;
    {
      std::lock_guard<std::mutex> lock(workerMutex_);
      if (attachmentsDue_) {
        attachmentsDue_ = false;
        pullAttach = !switching_.load();  // 换账号过程中不拉旧账号的附件
      }
    }
    if (pullAttach) pullAttachments();

    drainUploadQueue();
  }
}

/** 串行上传队列里的附件：失败按 2s / 6s / 20s / 60s 退避重试，5 次仍失败才放弃 */
bool App::drainUploadQueue() {
  bool uploaded = false;
  // 退避间隔：第 1 次失败等 2s，之后逐级拉长，最后一次重试在约 1.5 分钟后
  static const double kBackoff[] = {2000.0, 6000.0, 20000.0, 60000.0};

  while (!stopping_) {
    PendingUpload job;
    bool have = false;
    double now = static_cast<double>(GetTickCount64());
    {
      std::lock_guard<std::mutex> lock(uploadMutex_);
      // 只取已到期的任务：还在退避中的留在队列里，等下一轮循环
      for (size_t i = 0; i < uploadQueue_.size(); ++i) {
        if (uploadQueue_[i].dueAt <= now) {
          job = std::move(uploadQueue_[i]);
          uploadQueue_.erase(uploadQueue_.begin() +
                             static_cast<std::vector<PendingUpload>::difference_type>(i));
          have = true;
          break;
        }
      }
    }
    if (!have) break;

    if (uploadAttachment(job.name, job.bytes)) {
      uploaded = true;
      continue;
    }

    if (job.attempts + 1 >= 5) {
      qy::appendLog(logsDir(), "cloud",
                    "attachment upload gave up after 5 tries: " + job.name);
      continue;
    }
    ++job.attempts;
    size_t index = static_cast<size_t>(job.attempts) - 1;
    if (index >= sizeof(kBackoff) / sizeof(kBackoff[0])) {
      index = sizeof(kBackoff) / sizeof(kBackoff[0]) - 1;
    }
    job.dueAt = now + kBackoff[index];
    {
      std::lock_guard<std::mutex> lock(uploadMutex_);
      if (uploadQueue_.size() < 512) {
        uploadQueue_.push_back(std::move(job));
      } else {
        qy::appendLog(logsDir(), "cloud", "upload queue full, dropped: " + job.name);
      }
    }
  }
  return uploaded;
}

}  // namespace sp
