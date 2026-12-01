#include "dedupe.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <objbase.h>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

#include "hash.h"
#include "util.h"

namespace dd {

namespace fs = std::filesystem;

namespace {

struct FileRec {
  std::wstring path;
  uint64_t size = 0;
  uint64_t createdTicks = 0;
  std::string createdText;
  std::string ext;
  uint64_t hash = 0;
  bool hashed = false;
  int width = 0;
  int height = 0;
  double duration = 0;
  double fps = 0;
  std::vector<uint64_t> frameHashes;
  std::string md5;
};

std::string formatTimeText(uint64_t ticks) {
  if (ticks == 0) return std::string();
  FILETIME fileTime;
  fileTime.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFu);
  fileTime.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
  FILETIME local;
  if (!FileTimeToLocalFileTime(&fileTime, &local)) return std::string();
  SYSTEMTIME st{};
  if (!FileTimeToSystemTime(&local, &st)) return std::string();
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth,
                st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buffer;
}

bool statFile(const std::wstring& path, FileRec* rec) {
  WIN32_FILE_ATTRIBUTE_DATA info{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return false;
  if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  rec->path = path;
  rec->size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  rec->createdTicks = (static_cast<uint64_t>(info.ftCreationTime.dwHighDateTime) << 32) |
                      info.ftCreationTime.dwLowDateTime;
  rec->createdText = formatTimeText(rec->createdTicks);
  rec->ext = qy::toUtf8(qy::fileExtension(path));
  return true;
}

bool extensionAllowed(const std::set<std::wstring>& allowed, const std::wstring& path) {
  std::wstring ext = L"." + qy::fileExtension(path);
  return allowed.count(ext) > 0;
}

std::set<std::wstring> toSet(const std::vector<std::wstring>& values) {
  return std::set<std::wstring>(values.begin(), values.end());
}

// 递归/单层枚举文件；progress 用来报「正在枚举」，取消时清空结果
std::vector<std::wstring> enumerateFiles(const std::vector<std::wstring>& dirs, bool recursive,
                                         const std::set<std::wstring>& allowed,
                                         const std::set<std::wstring>& excluded,
                                         std::atomic<bool>* cancel) {
  std::vector<std::wstring> files;
  for (const auto& dir : dirs) {
    if (cancel && cancel->load()) break;
    std::error_code ec;
    if (!fs::is_directory(fs::path(dir), ec)) continue;
    auto visit = [&](const fs::path& entry) {
      if (!entry.has_filename()) return;
      std::wstring path = entry.wstring();
      std::wstring ext = L"." + qy::fileExtension(path);
      if (!allowed.empty() && allowed.count(ext) == 0) return;
      if (!excluded.empty() && excluded.count(ext) > 0) return;
      std::error_code statEc;
      if (!fs::is_regular_file(entry, statEc)) return;
      files.push_back(std::move(path));
    };

    if (recursive) {
      fs::recursive_directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, ec);
      fs::recursive_directory_iterator end;
      for (; !ec && it != end; it.increment(ec)) {
        if (cancel && cancel->load()) break;
        visit(it->path());
      }
    } else {
      fs::directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, ec);
      fs::directory_iterator end;
      for (; !ec && it != end; it.increment(ec)) {
        if (cancel && cancel->load()) break;
        visit(it->path());
      }
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

struct UnionFind {
  std::vector<int> parent;
  explicit UnionFind(size_t count) : parent(count) {
    for (size_t i = 0; i < count; ++i) parent[i] = static_cast<int>(i);
  }
  int find(int value) {
    while (parent[value] != value) {
      parent[value] = parent[parent[value]];
      value = parent[value];
    }
    return value;
  }
  void unite(int a, int b) {
    int rootA = find(a);
    int rootB = find(b);
    if (rootA != rootB) parent[rootB] = rootA;
  }
};

Json entryJson(const FileRec& rec) {
  Json item = Json::object();
  item.set("path", qy::toUtf8(rec.path));
  item.set("name", qy::toUtf8(qy::fileName(rec.path)));
  item.set("size", static_cast<double>(rec.size));
  item.set("ext", rec.ext);
  item.set("created", rec.createdText);
  if (rec.width > 0 && rec.height > 0) {
    item.set("width", rec.width);
    item.set("height", rec.height);
  }
  if (rec.duration > 0) {
    item.set("duration", rec.duration);
    item.set("fps", rec.fps);
  }
  return item;
}

// 按创建时间挑代表文件（与旧版一致：最早创建的那个保留），时间相同退化为路径序
int representativeIndex(const std::vector<int>& members, const std::vector<FileRec>& records) {
  int best = members.front();
  for (int index : members) {
    const FileRec& candidate = records[index];
    const FileRec& current = records[best];
    uint64_t candidateTicks = candidate.createdTicks ? candidate.createdTicks : UINT64_MAX;
    uint64_t currentTicks = current.createdTicks ? current.createdTicks : UINT64_MAX;
    if (candidateTicks < currentTicks ||
        (candidateTicks == currentTicks && candidate.path < current.path)) {
      best = index;
    }
  }
  return best;
}

Json buildGroupsJson(const std::vector<Json>& groups) {
  Json array = Json::array();
  for (const auto& group : groups) array.push(group);
  return array;
}

int workerCount(int maximum) {
  int cores = static_cast<int>(std::thread::hardware_concurrency());
  if (cores <= 0) cores = 4;
  int count = std::min(maximum, std::max(2, cores * 2));
  return count;
}

}  // namespace

// 日志用本地时间：公共的 nowIso() 给的是 UTC，写进日志会让用户看到的时间差 8 小时
std::string localStamp() {
  SYSTEMTIME local{};
  GetLocalTime(&local);
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", local.wYear, local.wMonth,
                local.wDay, local.wHour, local.wMinute, local.wSecond);
  return buffer;
}

std::string formatSize(double bytes) {
  const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  double value = bytes < 0 ? 0 : bytes;
  int unit = 0;
  while (value >= 1024.0 && unit < 4) {
    value /= 1024.0;
    ++unit;
  }
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, units[unit]);
  return buffer;
}

Engine::Engine(std::wstring appRoot, ConfigStore* config)
    : appRoot_(std::move(appRoot)), config_(config) {}

std::wstring Engine::logPath() const { return qy::joinPath(appRoot_, L"analysis_log.txt"); }

/* ------------------------------------------------------------------ 日志 */

void Engine::appendLogEntry(const std::string& entry) const {
  std::lock_guard<std::mutex> lock(logMutex_);
  std::wstring path = logPath();
  // 日志无上限会一直涨，而前端日志页是一次读全文，越读越慢；超过 2MB 就只保留尾部
  const unsigned long long kMaxLogBytes = 2ULL * 1024 * 1024;
  const unsigned long long kKeepBytes = 512ULL * 1024;
  WIN32_FILE_ATTRIBUTE_DATA attributes{};
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) &&
      attributes.nFileSizeHigh * 0x10000ULL + attributes.nFileSizeLow > kMaxLogBytes) {
    std::string tail = qy::readTextFile(path);
    if (tail.size() > kKeepBytes) {
      size_t cut = tail.size() - static_cast<size_t>(kKeepBytes);
      size_t next = tail.find("\n=====", cut);
      cut = next == std::string::npos ? cut : next + 1;
      tail.erase(0, cut);
      qy::writeTextFile(path, "（日志已自动截断，仅保留最近内容）\n" + tail);
    }
  }
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  WriteFile(file, entry.data(), static_cast<DWORD>(entry.size()), &written, nullptr);
  CloseHandle(file);
}

Json Engine::logRead() const {
  std::lock_guard<std::mutex> lock(logMutex_);
  Json result = Json::object();
  result.set("ok", true);
  result.set("text", qy::readTextFile(logPath()));
  return result;
}

Json Engine::logClear() {
  {
    std::lock_guard<std::mutex> lock(logMutex_);
    HANDLE file = CreateFileW(logPath().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
  Json result = Json::object();
  result.set("ok", true);
  return result;
}

Json Engine::logSave(const std::wstring& target) const {
  std::string text;
  {
    std::lock_guard<std::mutex> lock(logMutex_);
    text = qy::readTextFile(logPath());
  }
  Json result = Json::object();
  bool ok = qy::writeTextFile(target, text);
  result.set("ok", ok);
  if (!ok) result.set("message", "写入失败");
  return result;
}

/* ------------------------------------------------------------ 文件信息 */

Json Engine::fileInfo(const std::wstring& path) {
  FileRec rec;
  Json result = Json::object();
  if (!statFile(path, &rec)) {
    result.set("ok", false);
    return result;
  }
  if (extensionAllowed(toSet(config_->current().imageExtensions), path)) {
    ImageMeta meta;
    uint64_t hash = 0;
    int frames = 0;
    if (imagePhash(path, &hash, &meta, &frames)) {
      rec.width = meta.width;
      rec.height = meta.height;
    }
  }
  result.set("ok", true);
  result.set("file", entryJson(rec));
  return result;
}

/* ------------------------------------------------------------------ 扫描 */

Json Engine::scan(const Json& args, const std::function<void(const ScanProgress&)>& progress,
                  std::atomic<bool>* cancel) {
  const std::string mode = args.strAt("mode", "image");
  const bool recursive = args.boolAt("recursive", config_->current().recursive);
  const int threshold = static_cast<int>(args.numAt("threshold", config_->current().threshold));
  Config config = config_->current();

  std::vector<std::wstring> dirs;
  if (const Json* list = args.find("dirs"); list && list->isArray()) {
    for (const Json& item : list->items()) {
      if (item.isString() && !item.str().empty()) dirs.push_back(qy::toWide(item.str()));
    }
  }

  auto report = [&progress](double value, const std::string& message) {
    if (!progress) return;
    ScanProgress state;
    state.value = std::max(0.0, std::min(1.0, value));
    state.message = message;
    progress(state);
  };

  Json result = Json::object();
  result.set("ok", true);
  result.set("mode", mode);

  if (dirs.empty()) {
    result.set("ok", false);
    result.set("message", "请先选择要扫描的文件夹");
    return result;
  }

  report(0.0, "正在扫描 " + std::to_string(dirs.size()) + " 个文件夹...");

  /* --------------------------------------------------------- 空文件夹 */
  if (mode == "empty_folder") {
    std::vector<std::wstring> folders;
    int scanned = 0;
    for (const auto& dir : dirs) {
      if (cancel && cancel->load()) break;
      std::error_code ec;
      if (!fs::is_directory(fs::path(dir), ec)) continue;

      // 不能只看 fs::is_empty：A\B\C 里 C 为空时，B 此刻并不空，但删掉 C 后 B 也空了。
      // 所以要按“自底向上”推算——目录没有文件、且它的子目录都算空，它才算空。
      std::vector<std::wstring> allDirs;
      std::map<std::wstring, bool> hasFile;
      allDirs.push_back(dir);
      if (recursive) {
        fs::recursive_directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
          if (cancel && cancel->load()) break;
          std::error_code typeEc;
          std::wstring path = it->path().wstring();
          if (it->is_directory(typeEc)) {
            allDirs.push_back(path);
            ++scanned;
            if (scanned % 8 == 0) {
              double value = 0.95 * scanned / (scanned + 40.0);
              report(value, "正在扫描: " + qy::toUtf8(qy::fileName(path)) + "...");
            }
          } else {
            hasFile[qy::parentDir(path)] = true;
          }
        }
      }

      std::map<std::wstring, std::vector<std::wstring>> children;
      for (const auto& path : allDirs) {
        if (path != dir) children[qy::parentDir(path)].push_back(path);
      }
      // 深度大的先算，父目录才能看到子目录的结论
      std::sort(allDirs.begin(), allDirs.end(), [](const std::wstring& left, const std::wstring& right) {
        return std::count(left.begin(), left.end(), L'\\') >
               std::count(right.begin(), right.end(), L'\\');
      });
      std::map<std::wstring, bool> isEmpty;
      for (const auto& path : allDirs) {
        bool empty = !hasFile[path];
        if (empty) {
          for (const auto& child : children[path]) {
            if (!isEmpty[child]) {
              empty = false;
              break;
            }
          }
        }
        isEmpty[path] = empty;
        // 根目录本身不列出来，避免用户把整个扫描目录删掉
        if (empty && path != dir) folders.push_back(path);
      }
    }
    std::sort(folders.begin(), folders.end());
    folders.erase(std::unique(folders.begin(), folders.end()), folders.end());

    Json list = Json::array();
    for (const auto& folder : folders) {
      Json item = Json::object();
      item.set("path", qy::toUtf8(folder));
      item.set("name", qy::toUtf8(qy::fileName(folder)));
      list.push(item);
    }

    std::string dirsText;
    for (const auto& dir : dirs) {
      if (!dirsText.empty()) dirsText += "; ";
      dirsText += qy::toUtf8(dir);
    }

    std::string entry = "\n" + std::string(60, '=') + "\n扫描时间: " + localStamp() + "\n" +
                        "扫描类型: 空文件夹\n扫描目录: " + dirsText + "\n空文件夹数量: " +
                        std::to_string(folders.size()) + "\n";
    if (folders.empty()) {
      entry += "\n未发现空文件夹\n";
    } else {
      entry += "\n空文件夹列表:\n";
      int index = 0;
      for (const auto& folder : folders) {
        entry += "  " + std::to_string(++index) + ". " + qy::toUtf8(folder) + "\n";
      }
    }
    entry += std::string(60, '=') + "\n\n";
    appendLogEntry(entry);

    result.set("folders", list);
    result.set("totalFiles", static_cast<int>(folders.size()));
    report(1.0, "发现 " + std::to_string(folders.size()) + " 个空文件夹");
    return result;
  }

  /* ----------------------------------------------------- 图片/视频/文件 */
  bool imageMode = mode == "image";
  bool videoMode = mode == "video";

  std::set<std::wstring> allowed;
  std::set<std::wstring> excluded;
  if (imageMode) {
    allowed = toSet(config.imageExtensions);
  } else if (videoMode) {
    allowed = toSet(config.videoExtensions);
  } else {
    excluded = toSet(config.imageExtensions);
    for (const auto& ext : config.videoExtensions) excluded.insert(ext);
  }

  std::vector<std::wstring> files =
      enumerateFiles(dirs, recursive, allowed, excluded, cancel);
  if (files.empty()) {
    result.set("groups", Json::array());
    result.set("totalFiles", 0);
    report(1.0, "没有找到可扫描的文件");
    return result;
  }

  int total = static_cast<int>(files.size());
  report(0.0, "找到 " + std::to_string(total) + " 个文件，正在分析...");

  /* ------------------------------------------------------------ 重复文件 */
  if (!imageMode && !videoMode) {
    std::vector<FileRec> records(files.size());
    // 读不到元信息的文件绝不参与判重：否则它们 size 都是 0，会落进同一组被当成重复
    std::vector<int> statOk;
    int unreadable = 0;
    for (size_t i = 0; i < files.size(); ++i) {
      if (!statFile(files[i], &records[i])) {
        records[i].path = files[i];
        ++unreadable;
        continue;
      }
      statOk.push_back(static_cast<int>(i));
    }
    if (unreadable > 0) {
      report(0.05, "跳过 " + std::to_string(unreadable) + " 个无法读取的文件");
    }

    // 第一步：按大小分组，只给大小相同的文件算 MD5
    std::map<uint64_t, std::vector<int>> sizeGroups;
    for (int index : statOk) sizeGroups[records[index].size].push_back(index);

    std::vector<int> toHash;
    for (const auto& group : sizeGroups) {
      if (group.second.size() > 1) {
        for (int index : group.second) toHash.push_back(index);
      }
    }
    report(0.15, "按大小预筛，需要校验 " + std::to_string(toHash.size()) + " 个文件...");

    std::atomic<size_t> next{0};
    std::atomic<int> completed{0};
    int workers = workerCount(16);
    std::vector<std::thread> pool;
    for (int t = 0; t < workers; ++t) {
      pool.emplace_back([&]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (true) {
          size_t index = next.fetch_add(1);
          if (index >= toHash.size()) break;
          if (cancel && cancel->load()) break;
          FileRec& rec = records[toHash[index]];
          rec.md5 = md5File(rec.path);
          int done = ++completed;
          if (done % 32 == 0 || done == static_cast<int>(toHash.size())) {
            report(0.15 + 0.7 * done / static_cast<double>(toHash.size()),
                   "正在校验文件: " + std::to_string(done) + "/" + std::to_string(toHash.size()));
          }
        }
        CoUninitialize();
      });
    }
    for (auto& thread : pool) thread.join();

    std::map<std::string, std::vector<int>> md5Groups;
    for (int index : toHash) {
      if (!records[index].md5.empty()) md5Groups[records[index].md5].push_back(index);
    }

    std::vector<Json> groups;
    for (auto& group : md5Groups) {
      if (group.second.size() < 2) continue;
      std::sort(group.second.begin(), group.second.end(),
                [&](int a, int b) { return records[a].path < records[b].path; });
      int keep = group.second.front();
      Json item = Json::object();
      item.set("keep", entryJson(records[keep]));
      Json dups = Json::array();
      double reclaim = 0;
      for (size_t i = 1; i < group.second.size(); ++i) {
        dups.push(entryJson(records[group.second[i]]));
        reclaim += static_cast<double>(records[group.second[i]].size);
      }
      item.set("dups", dups);
      item.set("reclaim", reclaim);
      groups.push_back(item);
    }
    // 与图片/视频模式一致：可释放空间大的组排前面
    std::sort(groups.begin(), groups.end(), [](const Json& left, const Json& right) {
      return left.numAt("reclaim") > right.numAt("reclaim");
    });

    std::string dirsText;
    for (const auto& dir : dirs) {
      if (!dirsText.empty()) dirsText += "; ";
      dirsText += qy::toUtf8(dir);
    }
    double totalSize = 0;
    for (const auto& group : groups) {
      for (const Json& dup : group.find("dups")->items()) totalSize += dup.numAt("size");
    }
    int duplicateCount = 0;
    for (const auto& group : groups) duplicateCount += static_cast<int>(group.find("dups")->items().size());
    std::string entry = "\n" + std::string(60, '=') + "\n扫描时间: " + localStamp() +
            "\n扫描类型: 文件\n扫描目录: " + dirsText + "\n总文件数: " + std::to_string(total) +
            "\n重复组数: " + std::to_string(groups.size()) + "\n重复文件数: " +
            std::to_string(duplicateCount) + "\n可释放空间: " + formatSize(totalSize) + "\n";
    if (groups.empty()) {
      entry += "\n未发现重复文件\n";
    } else {
      entry += "\n重复文件详情:\n";
      int index = 0;
      for (const auto& group : groups) {
        entry += "\n组 " + std::to_string(++index) + ":\n";
        entry += "  保留: " + group.find("keep")->strAt("name") + "\n";
        const Json& dups = *group.find("dups");
        entry += "  重复文件 (" + std::to_string(dups.items().size()) + " 个):\n";
        for (const Json& dup : dups.items()) {
          entry += "    - " + dup.strAt("name") + " (" + formatSize(dup.numAt("size")) + ")\n";
        }
      }
    }
    entry += std::string(60, '=') + "\n\n";
    appendLogEntry(entry);

    result.set("groups", buildGroupsJson(groups));
    result.set("totalFiles", total);
    result.set("skipped", unreadable);
    report(1.0, "发现 " + std::to_string(groups.size()) + " 组重复文件");
    return result;
  }

  /* --------------------------------------------------------- 图片 / 视频 */
  std::vector<FileRec> records(files.size());
  for (size_t i = 0; i < files.size(); ++i) {
    if (!statFile(files[i], &records[i])) records[i].path = files[i];
  }

  const double hashWeight = imageMode ? 0.55 : 0.65;
  std::atomic<size_t> next{0};
  std::atomic<int> hashed{0};
  int workers = imageMode ? workerCount(16) : workerCount(8);
  std::vector<std::thread> pool;
  for (int t = 0; t < workers; ++t) {
    pool.emplace_back([&]() {
      CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      while (true) {
        size_t index = next.fetch_add(1);
        if (index >= records.size()) break;
        if (cancel && cancel->load()) break;
        FileRec& rec = records[index];
        if (imageMode) {
          ImageMeta meta;
          uint64_t hash = 0;
          int frames = 0;
          if (imagePhash(rec.path, &hash, &meta, &frames)) {
            rec.hash = hash;
            rec.hashed = true;
            rec.width = meta.width;
            rec.height = meta.height;
          }
        } else {
          std::vector<uint64_t> hashes;
          VideoInfo info;
          if (videoFrameHashes(rec.path, 5, &hashes, &info)) {
            rec.frameHashes = hashes;
            rec.hashed = true;
            rec.width = info.width;
            rec.height = info.height;
            rec.duration = info.duration;
            rec.fps = info.fps;
          }
        }
        int done = ++hashed;
        if (done % 8 == 0 || done == static_cast<int>(records.size())) {
          std::string label = imageMode ? "正在计算图片哈希: " : "正在分析视频: ";
          report(hashWeight * done / static_cast<double>(records.size()),
                 label + std::to_string(done) + "/" + std::to_string(records.size()) + " " +
                     qy::toUtf8(qy::fileName(rec.path)));
        }
      }
      CoUninitialize();
    });
  }
  for (auto& thread : pool) thread.join();

  std::vector<int> valid;
  for (size_t i = 0; i < records.size(); ++i) {
    if (records[i].hashed) valid.push_back(static_cast<int>(i));
  }

  UnionFind unionFind(records.size());

  // 先把「哈希完全相同」的文件直接聚组，只留一个代表参与两两比较。
  // 否则 N 张完全相同的图会白跑 N*(N-1)/2 次汉明距离，聚类结果不变。
  std::vector<int> unique;
  {
    std::map<std::string, std::vector<int>> exactBuckets;
    for (int index : valid) {
      std::string signature;
      if (imageMode) {
        char buffer[24];
        std::snprintf(buffer, sizeof(buffer), "%016llx",
                      static_cast<unsigned long long>(records[index].hash));
        signature = buffer;
      } else {
        for (uint64_t hash : records[index].frameHashes) {
          char buffer[24];
          std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
          signature += buffer;
        }
      }
      exactBuckets[signature].push_back(index);
    }
    for (auto& bucket : exactBuckets) {
      for (size_t i = 1; i < bucket.second.size(); ++i) {
        unionFind.unite(bucket.second.front(), bucket.second[i]);
      }
      unique.push_back(bucket.second.front());
    }
  }

  int pairs = 0;
  size_t totalPairs = unique.size() * (unique.size() - 1) / 2;

  for (size_t a = 0; a < unique.size(); ++a) {
    if (cancel && cancel->load()) break;
    for (size_t b = a + 1; b < unique.size(); ++b) {
      int indexA = unique[a];
      int indexB = unique[b];
      if (imageMode) {
        // 阈值 0 时只认哈希全等，上面已经处理完，这里无需再比
        if (threshold > 0 && hamming64(records[indexA].hash, records[indexB].hash) <= threshold) {
          unionFind.unite(indexA, indexB);
        }
      } else {
        double best = 0;
        for (uint64_t hashA : records[indexA].frameHashes) {
          int minimum = 64;
          for (uint64_t hashB : records[indexB].frameHashes) {
            int distance = hamming64(hashA, hashB);
            if (distance < minimum) minimum = distance;
          }
          best += minimum;
        }
        if (!records[indexA].frameHashes.empty()) {
          best /= static_cast<double>(records[indexA].frameHashes.size());
        }
        double similarity = std::max(0.0, std::min(1.0, 1.0 - best / 64.0));
        double required = 0.5 + (threshold / 10.0) * 0.4;
        if (similarity >= required) unionFind.unite(indexA, indexB);
      }
      ++pairs;
      if (totalPairs && pairs % 4096 == 0) {
        double value = hashWeight + (1.0 - hashWeight - 0.05) * pairs / totalPairs;
        report(value, std::string(imageMode ? "正在比较图片: " : "正在比较视频: ") +
                          std::to_string(pairs) + "/" + std::to_string(totalPairs));
      }
    }
  }

  std::map<int, std::vector<int>> buckets;
  for (int index : valid) buckets[unionFind.find(index)].push_back(index);

  std::vector<Json> groups;
  for (auto& bucket : buckets) {
    if (bucket.second.size() < 2) continue;
    int keep = representativeIndex(bucket.second, records);
    Json item = Json::object();
    item.set("keep", entryJson(records[keep]));
    Json dups = Json::array();
    double reclaim = 0;
    for (int index : bucket.second) {
      if (index == keep) continue;
      dups.push(entryJson(records[index]));
      reclaim += static_cast<double>(records[index].size);
    }
    item.set("dups", dups);
    item.set("reclaim", reclaim);
    groups.push_back(item);
  }

  std::sort(groups.begin(), groups.end(), [](const Json& left, const Json& right) {
    return left.numAt("reclaim") > right.numAt("reclaim");
  });

  std::string dirsText;
  for (const auto& dir : dirs) {
    if (!dirsText.empty()) dirsText += "; ";
    dirsText += qy::toUtf8(dir);
  }
  std::string typeText = imageMode ? "图片" : "视频";
  double totalSize = 0;
  for (const auto& group : groups) totalSize += group.numAt("reclaim");
  int duplicateCount = 0;
  for (const auto& group : groups) duplicateCount += static_cast<int>(group.find("dups")->items().size());

  std::string entry = "\n" + std::string(60, '=') + "\n扫描时间: " + localStamp() +
                      "\n扫描类型: " + typeText + "\n扫描目录: " + dirsText + "\n总文件数: " +
                      std::to_string(total) + "\n重复组数: " + std::to_string(groups.size()) +
                      "\n重复文件数: " + std::to_string(duplicateCount) + "\n可释放空间: " +
                      formatSize(totalSize) + "\n";
  if (groups.empty()) {
    entry += "\n未发现重复文件\n";
  } else {
    entry += "\n重复文件详情:\n";
    int index = 0;
    for (const auto& group : groups) {
      entry += "\n组 " + std::to_string(++index) + ":\n";
      entry += "  保留: " + group.find("keep")->strAt("name") + "\n";
      const Json& dups = *group.find("dups");
      entry += "  重复文件 (" + std::to_string(dups.items().size()) + " 个):\n";
      for (const Json& dup : dups.items()) {
        entry += "    - " + dup.strAt("name") + " (" + formatSize(dup.numAt("size")) + ")\n";
      }
    }
  }
  entry += std::string(60, '=') + "\n\n";
  appendLogEntry(entry);

  result.set("groups", buildGroupsJson(groups));
  result.set("totalFiles", total);
  result.set("skipped", static_cast<int>(records.size() - valid.size()));
  report(1.0, "发现 " + std::to_string(groups.size()) + " 组重复" + typeText + "，共 " +
                  std::to_string(duplicateCount) + " 个重复文件");
  return result;
}

/* ------------------------------------------------------------------ 删除 */

Json Engine::deletePaths(const std::vector<std::wstring>& paths, const std::wstring& kind) {
  Json result = Json::object();
  Json deleted = Json::array();
  Json failed = Json::array();
  std::vector<std::wstring> deletedPaths;
  std::vector<std::wstring> failedPaths;

  // 空文件夹要按“深的先删”：子目录删除后父目录才会变空，否则父目录删不掉
  std::vector<std::wstring> ordered = paths;
  std::sort(ordered.begin(), ordered.end(), [](const std::wstring& left, const std::wstring& right) {
    auto depth = [](const std::wstring& value) {
      return std::count(value.begin(), value.end(), L'\\');
    };
    return depth(left) > depth(right);
  });

  for (const auto& path : ordered) {
    bool ok = false;
    std::string message;
    if (kind == L"folder") {
      std::error_code ec;
      if (!fs::exists(fs::path(path), ec)) {
        message = "文件夹不存在";
      } else if (!fs::is_empty(fs::path(path), ec) || ec) {
        message = "文件夹不为空";
      } else if (RemoveDirectoryW(path.c_str())) {
        ok = true;
      } else {
        message = "删除失败（可能被占用）";
      }
    } else {
      if (DeleteFileW(path.c_str())) {
        ok = true;
      } else {
        DWORD error = GetLastError();
        // 只读文件用普通 DeleteFile 删不掉，去掉只读属性再试一次
        if (error == ERROR_ACCESS_DENIED) {
          SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
          if (DeleteFileW(path.c_str())) {
            ok = true;
          } else {
            error = GetLastError();
          }
        }
        if (!ok) message = error == ERROR_FILE_NOT_FOUND ? "文件不存在" : "删除失败（可能被占用）";
      }
    }
    if (ok) {
      deleted.push(qy::toUtf8(path));
      deletedPaths.push_back(path);
    } else {
      Json item = Json::object();
      item.set("path", qy::toUtf8(path));
      item.set("message", message);
      failed.push(item);
      failedPaths.push_back(path);
    }
  }

  std::string entry = "\n" + std::string(60, '=') + "\n删除时间: " + localStamp() + "\n" +
                      (kind == L"folder" ? "删除文件夹数: " : "删除文件数: ") +
                      std::to_string(deletedPaths.size()) + "\n";
  if (!deletedPaths.empty()) {
    entry += kind == L"folder" ? "\n已删除文件夹:\n" : "\n已删除文件:\n";
    for (const auto& path : deletedPaths) {
      entry += "  - ";
      entry += qy::toUtf8(kind == L"folder" ? path : qy::fileName(path));
      entry += "\n";
    }
  }
  if (!failedPaths.empty()) {
    entry += "\n删除失败 (" + std::to_string(failedPaths.size()) + " 个):\n";
    for (const auto& path : failedPaths) {
      entry += "  - ";
      entry += qy::toUtf8(kind == L"folder" ? path : qy::fileName(path));
      entry += "\n";
    }
  }
  entry += std::string(60, '=') + "\n\n";
  appendLogEntry(entry);

  result.set("ok", true);
  result.set("deleted", deleted);
  result.set("failed", failed);
  result.set("deletedCount", static_cast<int>(deletedPaths.size()));
  result.set("failedCount", static_cast<int>(failedPaths.size()));
  return result;
}

}  // namespace dd
