#include "launcher.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <set>
#include <thread>

#include <shobjidl.h>
#include <shellapi.h>

#include "util.h"

namespace qy {

namespace {

const char* kThemes[] = {"midnight", "graphite", "ocean", "lavender", "sakura", "dawn", "forest", "neon"};
const char* kIconIds[] = {"icon-01", "icon-02", "icon-03", "icon-04", "icon-05", "icon-06", "icon-07"};
const char* kDefaultIcon = "icon-01";

const wchar_t* kStarPageDir = L"StarPage";
const wchar_t* kCleanerDir = L"Cleaner";
const wchar_t* kClickerDir = L"Clicker";
const wchar_t* kDedupeDir = L"Dedupe";
const wchar_t* kMemCleanDir = L"MemClean";
const wchar_t* kOptimizeDir = L"Optimize";
const wchar_t* kMonitorDir = L"Monitor";
const wchar_t* kVideoDir = L"video";

bool isTheme(const std::string& value) {
  for (const char* theme : kThemes) {
    if (value == theme) return true;
  }
  return false;
}

bool isIconId(const std::string& value) {
  for (const char* id : kIconIds) {
    if (value == id) return true;
  }
  return false;
}

bool isRunnableExtension(const std::wstring& ext) {
  static const wchar_t* allowed[] = {L"exe", L"lnk", L"bat", L"cmd", L"appref-ms", L"url"};
  for (const wchar_t* item : allowed) {
    if (ext == item) return true;
  }
  return false;
}

std::wstring lowerWide(std::wstring value) {
  for (auto& c : value) c = static_cast<wchar_t>(towlower(c));
  return value;
}

static bool startsWithW(const std::wstring& text, const std::wstring& prefix) {
  return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

// 近似 Date.parse：只处理 ISO-8601 的 UTC 形式，非法值返回 0
double parseIsoMs(const std::string& text) {
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, ms = 0;
  if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d.%d", &year, &month, &day, &hour, &minute, &second,
                  &ms) < 6) {
    return 0.0;
  }
  SYSTEMTIME utc{};
  utc.wYear = static_cast<WORD>(year);
  utc.wMonth = static_cast<WORD>(month);
  utc.wDay = static_cast<WORD>(day);
  utc.wHour = static_cast<WORD>(hour);
  utc.wMinute = static_cast<WORD>(minute);
  utc.wSecond = static_cast<WORD>(second);
  utc.wMilliseconds = static_cast<WORD>(ms);
  FILETIME fileTime{};
  if (!SystemTimeToFileTime(&utc, &fileTime)) return 0.0;
  ULARGE_INTEGER value{};
  value.LowPart = fileTime.dwLowDateTime;
  value.HighPart = fileTime.dwHighDateTime;
  // FILETIME 起点 1601-01-01，换算成 Unix 毫秒
  return static_cast<double>(value.QuadPart / 10000ULL) - 11644473600000.0;
}

std::string stemOfPath(const std::string& path) {
  return toUtf8(fileStem(toWide(path)));
}

// 渲染层传来的条目 id 直接拼进路径，必须先过白名单，
// 否则 "..\\..\\x" 之类的值能让 meta 写/删到 apps 目录之外
bool isSafeId(const std::string& id) {
  if (id.size() < 4 || id.size() > 64) return false;
  for (char c : id) {
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-';
    if (!ok) return false;
  }
  return true;
}

}  // namespace

Launcher::Launcher() { resolveRoots(); }

void Launcher::resolveRoots() {
  std::wstring executableDir = exeDir();
  std::vector<std::wstring> candidates = {executableDir, parentDir(executableDir)};
  appRoot_ = executableDir;
  for (const auto& candidate : candidates) {
    if (fileExists(joinPath(joinPath(candidate, L"src"), L"renderer\\index.html"))) {
      appRoot_ = candidate;
      break;
    }
  }
  rendererDir_ = joinPath(joinPath(appRoot_, L"src"), L"renderer");
  assetsDir_ = joinPath(appRoot_, L"assets");
  toolsDir_ = joinPath(appRoot_, L"tools");
  // 便携包：appRoot\data 存在时把数据写在包内，不动用户的 %APPDATA%
  std::wstring portableData = joinPath(appRoot_, L"data");
  dataDir_ = dirExists(portableData) ? portableData : joinPath(appDataDir(), kAppName);
  appsDir_ = joinPath(dataDir_, L"apps");
  logDir_ = joinPath(dataDir_, L"logs");
  runtimeDir_ = joinPath(appRoot_, L"runtime");
  externDir_ = joinPath(appRoot_, L"extern");
  settingsPath_ = joinPath(dataDir_, L"settings.json");
  ensureDir(dataDir_);
  ensureDir(appsDir_);
  ensureDir(logDir_);
}

/* ------------------------------------------------------------------ 设置 */

Settings Launcher::readSettings() {
  Settings settings;
  bool ok = false;
  Json raw = Json::parse(readTextFile(settingsPath_), &ok);
  if (!ok || !raw.isObject()) return settings;
  std::string theme = raw.strAt("theme");
  std::string icon = raw.strAt("icon");
  if (isTheme(theme)) settings.theme = theme;
  if (isIconId(icon)) settings.icon = icon;
  settings.seedVersion = static_cast<int>(raw.numAt("seedVersion", 0));
  return settings;
}

bool Launcher::saveSettings(const Settings& settings) {
  Json data = Json::object();
  data.set("theme", settings.theme);
  data.set("icon", settings.icon);
  data.set("seedVersion", Json(settings.seedVersion));
  return writeTextFile(settingsPath_, data.dump(2) + "\n");
}

/* ------------------------------------------------------------------ 条目 */

std::wstring Launcher::appDir(const std::string& id) const { return joinPath(appsDir_, toWide(id)); }

std::wstring Launcher::metaFile(const std::string& id) const {
  return joinPath(appDir(id), L"meta.json");
}

std::wstring Launcher::iconFile(const std::string& id) const {
  return joinPath(appDir(id), L"icon.png");
}

std::vector<AppEntry> Launcher::loadApps() {
  std::vector<AppEntry> entries;
  for (const auto& dir : listSubDirectories(appsDir_)) {
    std::wstring id = fileName(dir);
    bool ok = false;
    Json meta = Json::parse(readTextFile(joinPath(dir, L"meta.json")), &ok);
    if (!ok || !meta.isObject()) continue;

    AppEntry entry;
    entry.id = toUtf8(id);
    entry.relative = meta.strAt("relative");
    if (!entry.relative.empty()) {
      entry.path = toUtf8(joinPath(appRoot_, toWide(entry.relative)));
    } else {
      entry.path = meta.strAt("path");
    }
    if (entry.path.empty()) continue;

    entry.name = meta.strAt("name");
    if (entry.name.empty()) entry.name = stemOfPath(entry.path);
    entry.launchType = meta.strAt("launchType");
    if (entry.launchType.empty()) entry.launchType = toUtf8(fileExtension(toWide(entry.path)));
    if (entry.launchType.empty()) entry.launchType = "exe";
    entry.args = meta.strAt("args");
    entry.note = meta.strAt("note");
    entry.favorite = meta.boolAt("favorite");
    entry.addedAt = meta.strAt("addedAt");
    entry.lastLaunchedAt = meta.strAt("lastLaunchedAt");
    entry.order = meta.has("order") ? meta.numAt("order", 0.0) : parseIsoMs(entry.addedAt);
    entries.push_back(entry);
  }

  std::sort(entries.begin(), entries.end(), [](const AppEntry& a, const AppEntry& b) {
    if (a.order != b.order) return a.order < b.order;
    if (a.addedAt != b.addedAt) return a.addedAt < b.addedAt;
    return a.id < b.id;
  });
  return entries;
}

double Launcher::nextOrder(const std::vector<AppEntry>& apps) {
  double max = 0.0;
  for (const auto& entry : apps) max = std::max(max, entry.order);
  return max + 1.0;
}

bool Launcher::saveApp(AppEntry entry) {
  ensureDir(appDir(entry.id));
  Json meta = Json::object();
  meta.set("name", entry.name);
  meta.set("path", entry.path);
  meta.set("relative", entry.relative);
  meta.set("launchType", entry.launchType);
  meta.set("args", entry.args);
  meta.set("note", entry.note);
  meta.set("favorite", entry.favorite);
  meta.set("addedAt", entry.addedAt.empty() ? nowIso() : entry.addedAt);
  if (entry.lastLaunchedAt.empty()) {
    meta.setNull("lastLaunchedAt");
  } else {
    meta.set("lastLaunchedAt", entry.lastLaunchedAt);
  }
  meta.set("order", entry.order);
  return writeTextFile(metaFile(entry.id), meta.dump(2) + "\n");
}

bool Launcher::patchApp(const std::string& id, const Json& patch) {
  bool ok = false;
  Json meta = Json::parse(readTextFile(metaFile(id)), &ok);
  if (!ok || !meta.isObject()) return false;
  for (const auto& member : patch.members()) meta.set(member.first, member.second);
  return writeTextFile(metaFile(id), meta.dump(2) + "\n");
}

void Launcher::removeApp(const std::string& id) {
  std::wstring target = appDir(id);
  std::wstring base = lowerWide(absolutePath(appsDir_));
  if (!startsWithW(lowerWide(absolutePath(target)), base)) return;
  removeTree(target);
}

/* ------------------------------------------------------------------ 图标 */

void Launcher::cacheIcon(const std::string& id, const std::wstring& target) {
  std::wstring out = iconFile(id);
  ensureDir(appDir(id));
  if (!extractIconPng(target, out, 128)) {
    appendLogF(logDir_, "icon", "extract icon failed: %s", toUtf8(target).c_str());
  }
}

void Launcher::cacheIconForSource(const std::string& id, const std::wstring& dir) {
  std::vector<std::wstring> candidates = {joinPath(joinPath(dir, L"build"), L"icon.png"),
                                          joinPath(joinPath(dir, L"assets"), L"icon.png"),
                                          joinPath(dir, L"icon.png")};
  for (const auto& candidate : candidates) {
    if (!fileExists(candidate)) continue;
    ensureDir(appDir(id));
    // 源图标往往是 1024px 原画（单张 1 MB 以上），落盘前统一缩到 128px
    if (scaleImageToPng(candidate, iconFile(id), 128)) return;
  }
  cacheIcon(id, dir);
}

// 图标走 https 虚拟主机（appsDir 映射成 icons.qingyan.local），页面自己缓存
std::string Launcher::iconUrl(const std::string& id) const {
  if (!fileExists(iconFile(id))) return std::string();
  return "https://icons.qingyan.local/" + id + "/icon.png";
}

void Launcher::compactIcons(size_t maxBytes) {
  for (const auto& entry : loadApps()) {
    std::wstring file = iconFile(entry.id);
    size_t before = fileExists(file) ? fileSize(file) : 0;
    // 两种情况都要重建：图标缺失（条目加进来时抓取失败），或还是 1024px 原画留下的巨图
    if (before != 0 && before <= maxBytes) continue;
    std::wstring target = toWide(entry.path);
    if (dirExists(target)) {
      cacheIconForSource(entry.id, target);
    } else {
      cacheIcon(entry.id, target);
    }
    size_t after = fileSize(iconFile(entry.id));
    appendLogF(logDir_, "icon", "compact %s: %zu -> %zu bytes", entry.name.c_str(), before, after);
  }
}

std::wstring Launcher::iconPngPath(const std::string& iconId) const {
  std::string safe = isIconId(iconId) ? iconId : kDefaultIcon;
  return joinPath(joinPath(assetsDir_, L"icons"), toWide(safe) + L".png");
}

std::wstring Launcher::mainIconPath() const { return joinPath(dataDir_, L"icon.ico"); }

bool Launcher::syncMainIcon(const std::string& iconId) {
  std::wstring png = iconPngPath(iconId);
  if (!fileExists(png)) {
    appendLogF(logDir_, "icon", "main icon png missing: %s", toUtf8(png).c_str());
    return false;
  }
  std::wstring out = mainIconPath();
  if (!writeIcoFromImage(png, out)) {
    appendLogF(logDir_, "icon", "main icon pack failed: %s", toUtf8(png).c_str());
    return false;
  }
  appendLogF(logDir_, "icon", "main icon -> %s", toUtf8(png).c_str());
  return true;
}
/* ------------------------------------------------------------------ 序列化 */

Json Launcher::appToJson(const AppEntry& entry) {
  Json item = Json::object();
  item.set("id", entry.id);
  item.set("name", entry.name);
  item.set("path", entry.path);
  item.set("relative", entry.relative);
  item.set("launchType", entry.launchType);
  item.set("args", entry.args);
  item.set("note", entry.note);
  item.set("favorite", entry.favorite);
  item.set("addedAt", entry.addedAt);
  if (entry.lastLaunchedAt.empty()) {
    item.setNull("lastLaunchedAt");
  } else {
    item.set("lastLaunchedAt", entry.lastLaunchedAt);
  }
  item.set("order", entry.order);
  item.set("missing", !pathExists(toWide(entry.path)));

  std::string icon = iconUrl(entry.id);
  if (icon.empty()) {
    item.setNull("icon");
  } else {
    item.set("icon", icon);
  }
  return item;
}

Json Launcher::resolveApps() {
  Json list = Json::array();
  for (const auto& entry : loadApps()) list.push(appToJson(entry));
  return list;
}

/* ------------------------------------------------------------------ 注册 */

int Launcher::addPrograms(const std::vector<std::wstring>& paths) {
  std::vector<AppEntry> existing = loadApps();
  std::set<std::wstring> known;
  for (const auto& entry : existing) known.insert(lowerWide(absolutePath(toWide(entry.path))));

  int added = 0;
  for (const auto& raw : paths) {
    if (raw.empty()) continue;
    std::wstring target = absolutePath(raw);
    if (!pathExists(target)) continue;
    if (known.count(lowerWide(target)) > 0) continue;

    if (dirExists(target)) {
      // 工具都已原生化，目录不再有 package.json：认 bin\<同名>.exe 或目录里任意 exe
      std::wstring stem = fileName(target);
      bool hasExe = fileExists(joinPath(joinPath(target, L"bin"), stem + L".exe"));
      if (!hasExe) {
        for (const auto& file : listFiles(target)) {
          if (fileExtension(file) == L"exe") {
            hasExe = true;
            break;
          }
        }
      }
      if (!hasExe) continue;
      AppEntry entry;
      entry.id = randomId();
      entry.name = toUtf8(stem);
      entry.path = toUtf8(target);
      entry.launchType = "source";
      entry.addedAt = nowIso();
      entry.order = nextOrder(existing);
      saveApp(entry);
      cacheIconForSource(entry.id, target);
      existing.push_back(entry);
      known.insert(lowerWide(target));
      ++added;
      continue;
    }

    std::wstring ext = fileExtension(target);
    if (!isRunnableExtension(ext)) continue;

    AppEntry entry;
    entry.id = randomId();
    entry.name = toUtf8(fileStem(target));
    entry.path = toUtf8(target);
    entry.launchType = toUtf8(ext);
    entry.addedAt = nowIso();
    entry.order = nextOrder(existing);
    saveApp(entry);
    cacheIcon(entry.id, target);
    existing.push_back(entry);
    known.insert(lowerWide(target));
    ++added;
  }
  return added;
}

std::vector<std::wstring> Launcher::pickPrograms(HWND owner) {
  std::vector<std::wstring> selected;

  HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  IFileOpenDialog* dialog = nullptr;
  HRESULT created = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog));
  if (SUCCEEDED(created) && dialog) {
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM);
    COMDLG_FILTERSPEC filters[2];
    filters[0].pszName = L"程序";
    filters[0].pszSpec = L"*.exe;*.lnk;*.bat;*.cmd;*.appref-ms;*.url";
    filters[1].pszName = L"所有文件";
    filters[1].pszSpec = L"*.*";
    dialog->SetFileTypes(2, filters);
    dialog->SetTitle(L"选择要添加的程序");
    dialog->SetOkButtonLabel(L"添加到启动器");

    if (SUCCEEDED(dialog->Show(owner))) {
      IShellItemArray* items = nullptr;
      if (SUCCEEDED(dialog->GetResults(&items)) && items) {
        DWORD count = 0;
        items->GetCount(&count);
        for (DWORD i = 0; i < count; ++i) {
          IShellItem* item = nullptr;
          if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
              selected.emplace_back(path);
              CoTaskMemFree(path);
            }
            item->Release();
          }
        }
        items->Release();
      }
    }
    dialog->Release();
  }
  if (SUCCEEDED(init)) CoUninitialize();
  return selected;
}

/* -------------------------------------------------------------- 首次种子 */

void Launcher::ensureNativeApp() {
  struct Option {
    const wchar_t* dir;
    const char* name;
    const char* note;
    bool favorite;
  };
  // 全部原生 C++ 版工具：只认 bin\<目录同名>.exe，条目一律迁移成 source 直跑原生程序
  static const Option options[] = {
      {kStarPageDir, "星页", "星页 · 本地笔记", true},
      {kCleanerDir, "清匣", "清匣 · 空间清理", false},
      {kClickerDir, "连点器", "连点器 · 鼠标自动点击", false},
      {kDedupeDir, "重复检测", "重复检测 · 图片/视频去重", false},
      {kOptimizeDir, "系统优化", "系统优化 · 重装脚本合集", false},
      {kVideoDir, "视频下载器", "视频下载器 · B站/抖音视频下载", false},
  };

  for (const auto& option : options) {
    std::wstring dir = joinPath(appRoot_, option.dir);
    std::wstring stem = fileName(dir);
    std::wstring exe = joinPath(joinPath(dir, L"bin"), stem + L".exe");
    if (!fileExists(exe)) continue;

    // 同名但指向别的目录（旧版目录、已删目录）的条目一律清掉，避免重复项与死项
    for (const auto& entry : loadApps()) {
      if (entry.name != option.name || entry.path.empty()) continue;
      if (lowerWide(absolutePath(toWide(entry.path))) == lowerWide(absolutePath(dir))) continue;
      removeApp(entry.id);
      appendLog(logDir_, "native", "remove foreign entry: " + entry.id + " path=" + entry.path);
    }

    std::wstring key = lowerWide(absolutePath(dir));
    std::vector<AppEntry> matches;
    for (const auto& entry : loadApps()) {
      bool hit = entry.relative == toUtf8(stem);
      if (!hit && !entry.path.empty()) {
        hit = lowerWide(absolutePath(toWide(entry.path))) == key;
      }
      if (hit) matches.push_back(entry);
    }

    if (!matches.empty()) {
      // 同一个工具可能因为历史种子重复出现，保留第一个，其余删掉
      for (size_t i = 1; i < matches.size(); ++i) {
        removeApp(matches[i].id);
        appendLog(logDir_, "native", "remove duplicate entry: " + matches[i].id);
      }
      const AppEntry& kept = matches.front();
      if (kept.launchType != "source" || !kept.args.empty() || kept.relative != toUtf8(stem)) {
        AppEntry updated = kept;
        updated.launchType = "source";
        updated.relative = toUtf8(stem);
        updated.path = toUtf8(dir);
        updated.args.clear();
        updated.note = option.note;
        saveApp(updated);
        appendLog(logDir_, "native", "migrate entry to native exe: " + kept.id);
      }
      continue;
    }

    AppEntry entry;
    entry.id = randomId();
    entry.name = option.name;
    entry.path = toUtf8(dir);
    entry.relative = toUtf8(stem);
    entry.launchType = "source";
    entry.args.clear();
    entry.note = option.note;
    entry.favorite = option.favorite;
    entry.addedAt = nowIso();
    entry.order = nextOrder(loadApps());
    saveApp(entry);
    cacheIconForSource(entry.id, dir);
  }
}

void Launcher::ensureMemCleanApp() {
  std::wstring dir = joinPath(appRoot_, kMemCleanDir);
  // 内存清理已改为原生 C++ 版：优先认 bin\MemClean.exe
  std::wstring exe = joinPath(joinPath(dir, L"bin"), L"MemClean.exe");
  if (!fileExists(exe)) return;

  std::wstring key = lowerWide(absolutePath(dir));
  // 同名但指向别处的旧条目（例如旧版目录）先清掉
  for (const auto& entry : loadApps()) {
    if (entry.name != "内存清理" || entry.path.empty()) continue;
    if (lowerWide(absolutePath(toWide(entry.path))) == key) continue;
    removeApp(entry.id);
    appendLog(logDir_, "memclean", "remove foreign entry: " + entry.id);
  }
  for (const auto& entry : loadApps()) {
    bool matches = entry.relative == "MemClean";
    if (!matches && !entry.path.empty()) {
      matches = lowerWide(absolutePath(toWide(entry.path))) == key;
    }
    if (!matches) continue;
    // 老条目是按 main.py 启动的，这里迁移到原生 exe
    if (entry.launchType != "source" || !entry.args.empty() || entry.relative.empty()) {
      AppEntry updated = entry;
      updated.launchType = "source";
      updated.relative = "MemClean";
      updated.args.clear();
      updated.note = "内存清理 · 一键释放运行内存";
      saveApp(updated);
      appendLog(logDir_, "memclean", "migrate entry to native exe: " + entry.id);
    }
    return;
  }

  AppEntry entry;
  entry.id = randomId();
  entry.name = "内存清理";
  entry.path = toUtf8(dir);
  entry.relative = "MemClean";
  entry.launchType = "source";
  entry.args.clear();
  entry.note = "内存清理 · 一键释放运行内存";
  entry.favorite = true;
  entry.addedAt = nowIso();
  entry.order = nextOrder(loadApps());
  saveApp(entry);
  cacheIconForSource(entry.id, dir);
}

void Launcher::ensureMonitorApp() {
  std::wstring dir = joinPath(appRoot_, kMonitorDir);
  // 监控器已改为原生 C++ 版：优先认 bin\Monitor.exe
  std::wstring exe = joinPath(joinPath(dir, L"bin"), L"Monitor.exe");
  if (!fileExists(exe)) return;

  // 同名但指向别处（旧版目录等）的条目先清掉
  std::wstring key = lowerWide(absolutePath(dir));
  for (const auto& entry : loadApps()) {
    if (entry.name != "监控器" || entry.path.empty()) continue;
    if (lowerWide(absolutePath(toWide(entry.path))) == key) continue;
    removeApp(entry.id);
    appendLog(logDir_, "monitor", "remove foreign entry: " + entry.id);
  }

  for (const auto& entry : loadApps()) {
    if (entry.relative != "Monitor") continue;
    // 老条目是按 PowerShell 脚本启动的，这里迁移到原生 exe（用户改过的备注不动）
    if (entry.launchType != "source" || !entry.args.empty()) {
      AppEntry updated = entry;
      updated.launchType = "source";
      updated.path = toUtf8(dir);
      updated.args.clear();
      saveApp(updated);
      appendLog(logDir_, "monitor", "migrate entry to native exe: " + entry.id);
    }
    return;
  }
  AppEntry entry;
  entry.id = randomId();
  entry.name = "监控器";
  entry.path = toUtf8(dir);
  entry.relative = "Monitor";
  entry.launchType = "source";
  entry.args.clear();
  entry.note = "监控器 · 桌面性能悬浮窗";
  entry.addedAt = nowIso();
  entry.order = nextOrder(loadApps());
  saveApp(entry);
  cacheIconForSource(entry.id, dir);
}

std::vector<std::wstring> Launcher::scanExternExes(const std::wstring& dir) {
  static const std::set<std::wstring> skip = {L"resources", L"locales", L"bin",  L"internal",
                                              L"tools",     L"node_modules", L"dist", L"build",
                                              L"lib",       L"libs"};
  std::vector<std::wstring> results;
  if (!dirExists(dir)) return results;

  std::vector<std::wstring> stack = {dir};
  while (!stack.empty()) {
    std::wstring current = stack.back();
    stack.pop_back();
    for (const auto& sub : listSubDirectories(current)) {
      if (skip.count(lowerWide(fileName(sub)))) continue;
      stack.push_back(sub);
    }
    for (const auto& file : listFiles(current)) {
      if (fileExtension(file) == L"exe") results.push_back(file);
    }
  }
  return results;
}

AppEntry Launcher::resolveExternName(const std::wstring& exePath) {
  struct Rule {
    const wchar_t* keyword;
    const char* name;
    const char* note;
  };
  static const Rule rules[] = {
      {L"ClearTools", "ClearTools 清理工具", "外部 · 清理工具"},
      {L"cpuz", "CPU-Z", "外部 · CPU 信息检测"},
      {L"optimizerduck", "Optimizer Duck", "外部 · 系统优化鸭"},
      {L"GeZi-download", "GeZi 下载器", "外部 · 下载工具"},
      {L"Motrix", "Motrix 下载器", "外部 · 多协议下载器"},
      {L"QuickMemoryTestOK", "QuickMemoryTestOK 内存测试", "外部 · 内存稳定性测试"},
  };

  std::wstring path = lowerWide(exePath);
  AppEntry entry;
  for (const auto& rule : rules) {
    if (path.find(lowerWide(rule.keyword)) != std::wstring::npos) {
      entry.name = rule.name;
      entry.note = rule.note;
      return entry;
    }
  }

  // 未命中映射：去掉扩展名与版本号尾巴
  std::wstring base = fileStem(exePath);
  while (true) {
    size_t cut = base.find_last_of(L"-_. \t");
    if (cut == std::wstring::npos || cut + 1 >= base.size()) break;
    std::wstring tail = lowerWide(base.substr(cut + 1));
    size_t start = 0;
    if (!tail.empty() && tail[0] == L'v') start = 1;
    bool digits = start < tail.size();
    for (size_t i = start; i < tail.size(); ++i) {
      wchar_t c = tail[i];
      if (!iswdigit(c) && c != L'.' && c != L'x') {
        digits = false;
        break;
      }
    }
    if (!digits && tail != L"x64" && tail != L"x86" && tail != L"portable" && tail != L"p") break;
    base = base.substr(0, cut);
  }
  while (!base.empty() && (base.back() == L' ' || base.back() == L'-' || base.back() == L'_')) {
    base.pop_back();
  }
  entry.name = base.empty() ? toUtf8(fileStem(exePath)) : toUtf8(base);
  entry.note = "外部程序";
  return entry;
}

void Launcher::ensureExternApps() {
  std::wstring dir = externDir_;
  if (!dirExists(dir)) return;
  std::vector<std::wstring> exes = scanExternExes(dir);
  if (exes.empty()) return;

  // 旧版目录里的同名外部程序属于重复项，先清掉（只认 extern\ 下的这一份）
  std::set<std::wstring> names;
  for (const auto& exe : exes) names.insert(lowerWide(fileName(exe)));
  std::wstring dirKey = lowerWide(absolutePath(dir));
  for (const auto& entry : loadApps()) {
    if (entry.launchType != "exe" || entry.path.empty()) continue;
    std::wstring path = lowerWide(absolutePath(toWide(entry.path)));
    std::wstring name = lowerWide(fileName(toWide(entry.path)));
    if (!names.count(name)) continue;
    if (path.find(dirKey) == 0) continue;
    removeApp(entry.id);
    appendLog(logDir_, "extern", "remove duplicate extern entry: " + entry.id + " path=" + entry.path);
  }

  std::set<std::wstring> existing;
  for (const auto& entry : loadApps()) existing.insert(lowerWide(absolutePath(toWide(entry.path))));

  for (const auto& exe : exes) {
    std::wstring resolved = lowerWide(absolutePath(exe));
    if (existing.count(resolved)) continue;
    AppEntry named = resolveExternName(exe);
    AppEntry entry;
    entry.id = randomId();
    entry.name = named.name;
    entry.note = named.note;
    entry.path = toUtf8(exe);
    entry.launchType = "exe";
    entry.addedAt = nowIso();
    entry.order = nextOrder(loadApps());
    saveApp(entry);
    cacheIcon(entry.id, exe);
    existing.insert(resolved);
  }
}

void Launcher::seedApps() {
  ensureNativeApp();
  ensureMemCleanApp();
  ensureMonitorApp();
  ensureExternApps();
}

/* ---------------------------------------------------------- 运行时前置检查 */

// 视频下载器的网页解析仍靠 Playwright + runtime\python。启动器不再静默下载几百 MB，
// 缺失时只记一条日志，安装交给 runtime\init-runtime.cmd。
void Launcher::warnMissingVideoRuntime() {
  if (!fileExists(joinPath(joinPath(appRoot_, kVideoDir), L"playwright_parser.py"))) return;
  std::wstring python = joinPath(joinPath(runtimeDir_, L"python"), L"python.exe");
  if (fileExists(python) && fileExists(joinPath(runtimeDir_, L"ready.json"))) return;
  appendLog(logDir_, "runtime",
            "视频下载器需要 Playwright：runtime\\python 缺失，请先运行 runtime\\init-runtime.cmd");
}

/* ---------------------------------------------------------------- 启动链路 */

// 已完成原生 C++ 重构的应用：bin 目录里与目录同名的 exe 就是它的入口
static std::wstring nativeBinaryIn(const std::wstring& dir) {
  std::wstring binDir = joinPath(dir, L"bin");
  if (!dirExists(binDir)) return std::wstring();
  std::wstring stem = lowerWide(fileStem(dir));
  std::wstring fallback;
  for (const auto& file : listFiles(binDir)) {
    if (fileExtension(file) != L"exe") continue;
    if (lowerWide(fileStem(file)) == stem) return file;
    if (fallback.empty()) fallback = file;
  }
  return fallback;
}

Json Launcher::launchFromSource(const AppEntry& entry) {
  Json result = Json::object();
  std::wstring dir = toWide(entry.path);

  // 原生 C++ 版（如星页）优先：直接跑 bin\<同名>.exe，不再拉起 Electron
  std::wstring nativeBinary = nativeBinaryIn(dir);
  if (!nativeBinary.empty()) {
    appendLogF(logDir_, "source-launch", "native exe=\"%s\" dir=%s",
               toUtf8(nativeBinary).c_str(), entry.path.c_str());
    HANDLE stdio = CreateFileW(joinPath(logDir_, L"source-stdio.log").c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE process = spawnProcess(nativeBinary, L"", dir, false, stdio);
    if (stdio) CloseHandle(stdio);
    if (!process) {
      result.set("ok", false);
      result.set("message", "启动原生程序失败：" + toUtf8(nativeBinary));
      return result;
    }
    CloseHandle(process);
    result.set("ok", true);
    return result;
  }

  // 全部工具均已原生化，不再有 Electron / Python 源码启动链路（旧实现见 git 历史）
  appendLog(logDir_, "source-launch", "missing native exe: " + entry.path);
  result.set("ok", false);
  result.set("message", "未找到原生程序（应为 bin\\" + toUtf8(fileName(dir)) + ".exe），请先构建");
  return result;
}

Json Launcher::runMemCleanSilent() {
  Json result = Json::object();
  std::wstring dir = joinPath(appRoot_, kMemCleanDir);

  // 内存清理已整体原生化，只有 bin\MemClean.exe 一条链路
  std::wstring nativeExe = nativeBinaryIn(dir);
  if (nativeExe.empty()) {
    result.set("ok", false);
    result.set("message", "找不到内存清理程序（bin\\MemClean.exe），请先构建");
    return result;
  }

  DWORD pid = GetCurrentProcessId();
  std::wstring report =
      joinPath(logDir_, L"memclean-report-" + std::to_wstring(pid) + L".json");
  DeleteFileW(report.c_str());

  appendLogF(logDir_, "memclean", "silent clean start exe=%s", toUtf8(nativeExe).c_str());
  HANDLE process = spawnProcess(nativeExe, L"--clean --report \"" + report + L"\"", dir, true,
                                nullptr);
  if (!process) {
    result.set("ok", false);
    result.set("message", "无法启动内存清理进程");
    return result;
  }

  DWORD code = 1;
  bool finished = waitExit(process, 120000, &code);
  if (!finished) TerminateProcess(process, 1);
  CloseHandle(process);

  bool ok = false;
  Json payload = Json::parse(readTextFile(report), &ok);
  DeleteFileW(report.c_str());
  if (!ok || !payload.isObject() || !payload.find("result")) {
    appendLogF(logDir_, "memclean", "silent clean failed code=%lu", static_cast<unsigned long>(code));
    result.set("ok", false);
    result.set("message", code == 0 ? "清理结果读取失败" : "清理进程退出码 " + std::to_string(code));
    return result;
  }

  result.set("ok", true);
  result.set("result", *payload.find("result"));
  return result;
}

Json Launcher::launch(const std::string& id) {
  Json failure = Json::object();
  std::vector<AppEntry> apps = loadApps();
  auto found = std::find_if(apps.begin(), apps.end(),
                            [&id](const AppEntry& entry) { return entry.id == id; });
  if (found == apps.end()) {
    failure.set("ok", false);
    failure.set("message", "找不到这个程序条目");
    return failure;
  }

  const AppEntry& entry = *found;
  if (!pathExists(toWide(entry.path))) {
    failure.set("ok", false);
    if (entry.launchType == "source") {
      failure.set("message", "工具目录不存在");
    } else {
      failure.set("message", "源文件路径已失效");
    }
    return failure;
  }

  Json result = Json::object();
  if (entry.launchType == "source") {
    result = launchFromSource(entry);
  } else if (entry.launchType == "url") {
    std::wstring error;
    if (!shellOpenUrl(toWide(entry.path), &error)) {
      appendLog(logDir_, "app-launch", "open url failed: " + entry.path + " " + toUtf8(error));
      result.set("ok", false);
      result.set("message", toUtf8(error));
      return result;
    }
    result.set("ok", true);
  } else {
    appendLog(logDir_, "app-launch", "open path=" + entry.path + " type=" + entry.launchType);
    std::wstring error;
    if (!shellOpen(toWide(entry.path), &error)) {
      result.set("ok", false);
      result.set("message", toUtf8(error));
      return result;
    }
    result.set("ok", true);
  }

  if (result.boolAt("ok")) {
    Json patch = Json::object();
    patch.set("lastLaunchedAt", nowIso());
    patchApp(id, patch);
  }
  return result;
}

/* ------------------------------------------------------------------ 分发 */

Json Launcher::dispatch(const std::string& method, const Json& args) {
  // 文件选择框是模态的：必须在 UI 线程调用，而且不能持锁，
  // 否则对话框开着的时候其他 IPC（列表、启动）全被堵住
  if (method == "launcher:add") {
    std::vector<std::wstring> selected = pickPrograms(owner_);
    std::lock_guard<std::mutex> guard(mutex_);
    Json result = Json::object();
    result.set("added", selected.empty() ? 0 : addPrograms(selected));
    result.set("apps", resolveApps());
    return result;
  }

  // 内存清理最长跑 120 秒，走独立线程；它不读写条目数据，因此不进条目锁
  if (method == "memclean:clean") return runMemCleanSilent();

  std::lock_guard<std::mutex> guard(mutex_);
  auto idArg = [&args]() {
    std::string id = args.str();
    return isSafeId(id) ? id : std::string();
  };

  if (method == "launcher:list") return resolveApps();

  if (method == "launcher:add-paths") {
    std::vector<std::wstring> paths;
    if (args.isArray()) {
      for (const auto& item : args.items()) {
        if (item.isString() && !item.str().empty()) paths.push_back(toWide(item.str()));
      }
    }
    Json result = Json::object();
    result.set("added", addPrograms(paths));
    result.set("apps", resolveApps());
    return result;
  }

  if (method == "launcher:remove") {
    std::string id = idArg();
    if (!id.empty()) removeApp(id);
    return resolveApps();
  }

  if (method == "launcher:remove-missing") {
    for (const auto& entry : loadApps()) {
      if (!pathExists(toWide(entry.path))) removeApp(entry.id);
    }
    return resolveApps();
  }

  if (method == "launcher:favorite") {
    std::string id = idArg();
    if (id.empty()) return resolveApps();
    bool ok = false;
    Json meta = Json::parse(readTextFile(metaFile(id)), &ok);
    if (ok && meta.isObject()) {
      Json patch = Json::object();
      patch.set("favorite", !meta.boolAt("favorite"));
      patchApp(id, patch);
    }
    return resolveApps();
  }

  if (method == "launcher:reorder") {
    if (!args.isArray()) return resolveApps();
    std::vector<AppEntry> apps = loadApps();
    std::map<std::string, AppEntry> known;
    for (const auto& entry : apps) known[entry.id] = entry;

    std::vector<std::string> ordered;
    std::set<std::string> seen;
    for (const auto& item : args.items()) {
      if (!item.isString()) continue;
      std::string id = item.str();
      if (!known.count(id) || seen.count(id)) continue;
      seen.insert(id);
      ordered.push_back(id);
    }
    for (const auto& entry : apps) {
      if (!seen.count(entry.id)) ordered.push_back(entry.id);
    }

    for (size_t i = 0; i < ordered.size(); ++i) {
      Json patch = Json::object();
      patch.set("order", static_cast<double>(i));
      patchApp(ordered[i], patch);
    }
    return resolveApps();
  }

  if (method == "launcher:launch") {
    std::string id = idArg();
    if (id.empty()) {
      Json failure = Json::object();
      failure.set("ok", false);
      failure.set("message", "找不到这个程序条目");
      return failure;
    }
    return launch(id);
  }

  if (method == "launcher:reveal") {
    std::string id = idArg();
    for (const auto& entry : loadApps()) {
      if (entry.id == id) {
        shellReveal(toWide(entry.path));
        return Json(true);
      }
    }
    return Json(false);
  }

  if (method == "launcher:open-app-dir") {
    std::string id = idArg();
    if (id.empty()) return Json(false);
    std::wstring error;
    shellOpen(appDir(id), &error);
    return Json(true);
  }

  if (method == "launcher:clear") {
    for (const auto& entry : loadApps()) removeApp(entry.id);
    return resolveApps();
  }

  if (method == "settings:get") {
    Settings settings = readSettings();
    Json result = Json::object();
    result.set("theme", settings.theme);
    result.set("icon", settings.icon);
    result.set("seedVersion", Json(settings.seedVersion));
    // 开机启动以注册表为准，settings.json 只做展示缓存
    result.set("autoStart", Json(isAutoStartEnabled()));
    return result;
  }

  if (method == "settings:autostart") {
    bool enabled = args.boolean();
    std::wstring command = L"\"" + joinPath(exeDir(), L"QingYan.exe") + L"\" --tray";
    std::wstring error;
    bool ok = setAutoStart(enabled, command, &error);
    if (!ok) {
      appendLogF(logDir_, "launcher", "autostart failed: %s", toUtf8(error).c_str());
    } else {
      appendLogF(logDir_, "launcher", "autostart -> %s", enabled ? "on" : "off");
    }
    Json result = Json::object();
    result.set("ok", Json(ok));
    result.set("autoStart", Json(isAutoStartEnabled()));
    if (!ok) result.set("message", toUtf8(error));
    return result;
  }

  if (method == "settings:theme") {
    std::string theme = args.str();
    if (isTheme(theme)) {
      Settings settings = readSettings();
      settings.theme = theme;
      saveSettings(settings);
    }
    Settings now = readSettings();
    Json result = Json::object();
    result.set("theme", now.theme);
    result.set("icon", now.icon);
    result.set("seedVersion", Json(now.seedVersion));
    return result;
  }

  if (method == "settings:icon") {
    std::string icon = args.str();
    if (isIconId(icon)) {
      Settings settings = readSettings();
      settings.icon = icon;
      saveSettings(settings);
      // 选中图标必须落成一份 ICO：窗口和托盘读的是文件，不会去解码 PNG
      syncMainIcon(settings.icon);
      if (onIconChanged_) onIconChanged_();
    }
    Settings now = readSettings();
    Json result = Json::object();
    result.set("theme", now.theme);
    result.set("icon", now.icon);
    result.set("seedVersion", Json(now.seedVersion));
    return result;
  }

  if (method == "app:icons") {
    Json list = Json::array();
    for (const char* id : kIconIds) {
      Json item = Json::object();
      item.set("id", id);
      // 主图标也走 https：优先用 output 里导出的 128px 缩略图，没有再退回原画
      std::wstring thumbFile =
          joinPath(joinPath(joinPath(assetsDir_, L"icons"), L"thumb"), toWide(id) + L".png");
      std::string thumb;
      if (fileExists(thumbFile)) {
        thumb = std::string("https://assets.qingyan.local/icons/thumb/") + id + ".png";
      } else if (fileExists(iconPngPath(id))) {
        thumb = std::string("https://assets.qingyan.local/icons/") + id + ".png";
      }
      if (thumb.empty()) {
        item.setNull("thumb");
      } else {
        item.set("thumb", thumb);
      }
      list.push(item);
    }
    return list;
  }

  if (method == "app:info") {
    Json result = Json::object();
    result.set("name", std::string("清砚"));
    result.set("version", std::string("0.2.0"));
    result.set("electron", std::string("WebView2"));
    result.set("runtime", std::string("WebView2"));
    std::wstring platform = L"win32 x64";
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    if (info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) platform = L"win32 arm64";
    result.set("platform", toUtf8(platform));
    result.set("appsDir", toUtf8(appsDir_));
    result.set("settingsPath", toUtf8(settingsPath_));
    return result;
  }

  if (method == "app:open-data-dir") {
    ensureDir(appsDir_);
    std::wstring error;
    shellOpen(dataDir_, &error);
    return Json(true);
  }

  Json empty;
  return empty;
}

}  // namespace qy
