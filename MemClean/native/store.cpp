// 配置与结果存储：config.json（定时清理设置）与 data/last-result.json（最近一次结果）。
// 写入一律走临时文件 + MoveFileEx，避免界面读到半截 JSON。
#include "memclean.h"

#include <ctime>

#include "util.h"

namespace mc {

namespace {

bool readJson(const std::wstring& path, Json* out, bool* ok) {
  *ok = false;
  if (out) *out = Json();
  std::string text = qy::readTextFile(path);
  if (text.empty()) return false;
  bool good = false;
  Json value = Json::parse(text, &good);
  if (!good) return false;
  *ok = true;
  if (out) *out = value;
  return true;
}

bool writeJson(const std::wstring& path, const Json& data) {
  std::wstring folder = qy::parentDir(path);
  if (!folder.empty()) qy::ensureDir(folder);
  std::wstring temp = path + L".tmp";
  if (!qy::writeTextFile(temp, data.dump(2) + "\n")) return false;
  return MoveFileExW(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

std::string localIsoNow() {
  std::time_t stamp = std::time(nullptr);
  std::tm local{};
  localtime_s(&local, &stamp);
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d", local.tm_year + 1900,
                local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
  return buffer;
}

bool parseIso(const std::string& text, std::tm* out) {
  if (text.size() < 19) return false;
  std::tm tm{};
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute,
                  &second) != 6) {
    return false;
  }
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_sec = second;
  tm.tm_isdst = -1;
  *out = tm;
  return true;
}

int depthRank(const std::string& depth) { return depth == "deep" ? 1 : 0; }

}  // namespace

Paths gPaths;

const wchar_t* const kAppName = L"内存清理";
const wchar_t* const kWindowClass = L"MemCleanNativeWindow";
const wchar_t* const kPageHost = L"app.memclean.local";

Paths resolvePaths() {
  Paths paths;
  std::wstring exe = qy::exeDir();
  std::vector<std::wstring> candidates = {exe, qy::parentDir(exe), qy::parentDir(qy::parentDir(exe))};
  paths.appDir = qy::parentDir(exe);
  for (const auto& candidate : candidates) {
    if (qy::fileExists(qy::joinPath(qy::joinPath(candidate, L"src"), L"index.html"))) {
      paths.appDir = candidate;
      break;
    }
  }
  paths.dataDir = qy::joinPath(paths.appDir, L"data");
  paths.configFile = qy::joinPath(paths.appDir, L"config.json");
  paths.resultFile = qy::joinPath(paths.dataDir, L"last-result.json");
  paths.pageDir = qy::joinPath(paths.appDir, L"src");
  paths.logsDir = qy::joinPath(paths.dataDir, L"logs");
  return paths;
}

/* ------------------------------------------------------------------ 配置 */

Json loadConfig() {
  Json raw;
  bool ok = false;
  readJson(gPaths.configFile, &raw, &ok);
  bool configured = ok && raw.isObject();
  if (!configured) raw = Json::object();

  int minutes = kDefaultInterval;
  const Json* rawMinutes = raw.find("intervalMinutes");
  if (rawMinutes && rawMinutes->isNumber()) {
    minutes = static_cast<int>(rawMinutes->num());
  }
  if (minutes < 1) minutes = 0;

  std::string depth = raw.strAt("depth");
  if (depth != "light" && depth != "deep") depth = "light";

  bool enabled = raw.boolAt("enabled", false) && minutes > 0;

  Json config = Json::object();
  config.set("enabled", enabled);
  config.set("intervalMinutes", minutes);
  // 托盘「暂停」与界面「关闭」区分开：暂停保留间隔，关闭不显示倒计时
  config.set("paused", raw.boolAt("paused", false) && !raw.boolAt("enabled", false) && minutes > 0);
  config.set("depth", depth);
  config.set("configured", configured);
  return config;
}

Json saveConfig(const Json& patch) {
  Json config = loadConfig();
  if (patch.isObject()) {
    for (const auto& member : patch.members()) {
      if (member.first == "configured") continue;
      config.set(member.first, member.second);
    }
  }

  // 规范化后再落盘，避免把非法值写进文件
  Json payload = Json::object();
  payload.set("enabled", config.boolAt("enabled", false));
  payload.set("intervalMinutes", static_cast<int>(config.numAt("intervalMinutes", kDefaultInterval)));
  payload.set("paused", config.boolAt("paused", false));
  payload.set("depth", depthRank(config.strAt("depth")) ? "deep" : "light");
  writeJson(gPaths.configFile, payload);

  Json saved = loadConfig();
  saved.set("configured", true);
  return saved;
}

/* ------------------------------------------------------------------ 结果 */

Json saveResult(const Json& result, const std::string& mode) {
  Json data = result.isObject() ? result : Json::object();
  data.set("at", localIsoNow());
  data.set("mode", mode);
  writeJson(gPaths.resultFile, data);
  return data;
}

Json loadLastResult() {
  Json raw;
  bool ok = false;
  readJson(gPaths.resultFile, &raw, &ok);
  if (!ok || !raw.isObject() || !raw.has("delta")) return Json();
  return raw;
}

bool writeReport(const std::wstring& path, const Json& result) {
  Json payload = Json::object();
  payload.set("ok", true);
  payload.set("result", result);
  return writeJson(path, payload);
}

/* ------------------------------------------------------------------ 文本 */

std::string formatBytes(double value) {
  double number = std::fabs(value);
  static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  int index = 0;
  while (number >= 1024 && index < 4) {
    number /= 1024.0;
    ++index;
  }
  char buffer[48];
  if (index <= 1) {
    std::snprintf(buffer, sizeof(buffer), "%d %s", static_cast<int>(number + 0.5), units[index]);
  } else if (number < 10) {
    std::snprintf(buffer, sizeof(buffer), "%.2f %s", number, units[index]);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1f %s", number, units[index]);
  }
  return buffer;
}

std::string formatMinutes(int minutes) {
  if (minutes <= 0) return "关闭";
  if (minutes % 60 == 0) return std::to_string(minutes / 60) + " 小时";
  if (minutes > 60) {
    return std::to_string(minutes / 60) + " 小时 " + std::to_string(minutes % 60) + " 分";
  }
  return std::to_string(minutes) + " 分钟";
}

std::string summaryText(const Json& result) {
  int delta = static_cast<int>(result.numAt("delta", 0));
  std::string text = delta > 0 ? "释放 " + formatBytes(delta) : "可用内存无明显变化";
  const Json* metrics = result.find("metrics");
  if (metrics && metrics->isObject()) {
    double trimmed = metrics->numAt("trimmed_bytes", -1);
    if (trimmed > 0) text += " · 工作集 " + formatBytes(trimmed);
  }
  const Json* counts = result.find("counts");
  if (counts && counts->isObject()) {
    int partial = static_cast<int>(counts->numAt("partial", 0));
    int skipped = static_cast<int>(counts->numAt("skipped", 0));
    int failed = static_cast<int>(counts->numAt("failed", 0));
    if (partial) text += " · 部分完成 " + std::to_string(partial) + " 项";
    if (skipped) text += " · 跳过 " + std::to_string(skipped) + " 项";
    if (failed) text += " · 失败 " + std::to_string(failed) + " 项";
  }
  return text;
}

std::string timeText(const std::string& isoText) {
  std::tm moment{};
  if (!parseIso(isoText, &moment)) return "";
  std::time_t stamp = std::time(nullptr);
  std::tm now{};
  localtime_s(&now, &stamp);
  bool today = moment.tm_year == now.tm_year && moment.tm_mon == now.tm_mon &&
               moment.tm_mday == now.tm_mday;
  char buffer[32];
  if (today) {
    std::snprintf(buffer, sizeof(buffer), "今天 %02d:%02d", moment.tm_hour, moment.tm_min);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%02d-%02d %02d:%02d", moment.tm_mon + 1, moment.tm_mday,
                  moment.tm_hour, moment.tm_min);
  }
  return buffer;
}

}  // namespace mc
