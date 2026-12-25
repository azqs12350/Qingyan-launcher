#include "dedupe.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "hash.h"
#include "util.h"

namespace dd {

namespace fs = std::filesystem;

namespace {

/* ------------------------------------------------------------- 记录与工具 */

struct FileRec {
  std::wstring path;
  uint64_t size = 0;
  uint64_t createdTicks = 0;
  uint64_t modifiedTicks = 0;
  std::string createdText;
  std::string ext;
  std::vector<uint64_t> hashes;  // 图片 1~3 帧 / 视频 5 帧
  std::string sample;            // 重复文件模式：头/中/尾采样摘要
  std::string md5;
  bool hashed = false;
  int width = 0;
  int height = 0;
  double duration = 0;
  double fps = 0;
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

// 一次 GetFileAttributesExW 同时拿到大小、创建时间与修改时间：
// 枚举时不再额外走一次 fs::is_regular_file，百万文件能省掉百万次 syscall
std::wstring withLongPath(const std::wstring& raw);  // 定义在下面，这里先用

bool statFile(const std::wstring& path, FileRec* rec) {
  WIN32_FILE_ATTRIBUTE_DATA info{};
  if (!GetFileAttributesExW(withLongPath(path).c_str(), GetFileExInfoStandard, &info)) return false;
  if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  rec->path = path;
  rec->size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  rec->createdTicks = (static_cast<uint64_t>(info.ftCreationTime.dwHighDateTime) << 32) |
                      info.ftCreationTime.dwLowDateTime;
  rec->modifiedTicks = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
                       info.ftLastWriteTime.dwLowDateTime;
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

// 大小写不敏感地判断 child 是否位于 parent 之下（递归扫描的包含关系）
bool isUnderPath(const std::wstring& child, const std::wstring& parent) {
  if (parent.empty() || child.size() <= parent.size()) return false;
  if (_wcsnicmp(child.c_str(), parent.c_str(), parent.size()) != 0) return false;
  // 盘根目录已经带尾分隔符，直接前缀命中即可
  if (parent.back() == L'\\' || parent.back() == L'/') return true;
  return child[parent.size()] == L'\\' || child[parent.size()] == L'/';
}

// 用户同时选了父目录和子目录时，子目录会被父目录覆盖：
// 既避免重复枚举同一批文件（否则同一文件的两条记录会被判成互为副本），也少扫一遍
std::vector<std::wstring> pruneDirs(const std::vector<std::wstring>& dirs) {
  std::vector<std::wstring> list;
  for (const auto& raw : dirs) {
    std::wstring path = raw;
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    if (path.size() == 2 && path[1] == L':') path.push_back(L'\\');  // 盘根目录
    if (path.empty()) continue;
    bool duplicate = false;
    for (const auto& item : list) {
      if (_wcsicmp(item.c_str(), path.c_str()) == 0) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) list.push_back(path);
  }

  std::vector<std::wstring> kept;
  for (size_t i = 0; i < list.size(); ++i) {
    bool covered = false;
    for (size_t j = 0; j < list.size(); ++j) {
      if (i != j && isUnderPath(list[i], list[j])) {
        covered = true;
        break;
      }
    }
    if (!covered) kept.push_back(list[i]);
  }
  return kept;
}

/* ------------------------------------------------------- 长路径与目录遍历 */

// Win32 默认只有 MAX_PATH；统一加 \\?\ 前缀（绝对路径、不做规范化）之后，
// 260 以上的路径也能枚举、哈希和删除，不需要系统打开 LongPathsEnabled
std::wstring withLongPath(const std::wstring& raw) {
  if (raw.empty()) return raw;
  if (raw.size() >= 4 && raw.compare(0, 4, L"\\\\?\\") == 0) return raw;
  std::wstring path = raw;
  std::replace(path.begin(), path.end(), L'/', L'\\');
  while (path.size() > 3 && path.back() == L'\\') path.pop_back();
  if (path.size() >= 2 && path[1] == L':') return L"\\\\?\\" + path;
  if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
    return L"\\\\?\\UNC\\" + path.substr(2);
  }
  return L"\\\\?\\" + path;
}

#ifndef FIND_FIRST_EX_LARGE_FETCH
#define FIND_FIRST_EX_LARGE_FETCH 2
#endif

struct WalkStats {
  int skippedDirs = 0;   // 没进/进不去的目录：重解析点、系统目录、无权限
  int skippedLinks = 0;  // 被跳过的重解析点条目：符号链接 / junction / 云端占位文件
  int visitedDirs = 0;
};

// 用 FindFirstFile 判断目录里还有没有条目（fs::is_empty 不支持超长路径）
bool hasChildren(const std::wstring& longDir) {
  WIN32_FIND_DATAW data{};
  HANDLE handle = FindFirstFileExW((longDir + L"\\*").c_str(), FindExInfoBasic, &data,
                                   FindExSearchNameMatch, nullptr, 0);
  if (handle == INVALID_HANDLE_VALUE) return true;  // 打不开就当不为空，避免误删
  bool found = false;
  do {
    if (data.cFileName[0] == L'.' &&
        (data.cFileName[1] == 0 ||
         (data.cFileName[1] == L'.' && data.cFileName[2] == 0))) {
      continue;
    }
    found = true;
    break;
  } while (FindNextFileW(handle, &data));
  FindClose(handle);
  return found;
}

// 用 FindFirstFile 的返回直接填记录：属性、大小、创建/修改时间一次到位，不再补一次 stat
bool fillFromFind(const std::wstring& path, const WIN32_FIND_DATAW& data, FileRec* rec) {
  if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  rec->path = path;
  rec->size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
  rec->createdTicks = (static_cast<uint64_t>(data.ftCreationTime.dwHighDateTime) << 32) |
                      data.ftCreationTime.dwLowDateTime;
  rec->modifiedTicks = (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                       data.ftLastWriteTime.dwLowDateTime;
  rec->createdText = formatTimeText(rec->createdTicks);
  rec->ext = qy::toUtf8(qy::fileExtension(path));
  return true;
}

struct WalkCallbacks {
  std::function<void(const std::wstring&)> onDir;
  std::function<void(const std::wstring&, const WIN32_FIND_DATAW&)> onFile;
  // 这个目录里存在没被枚举到的东西（打不开、被跳过的链接/云文件/系统目录）。
  // 「空文件夹」判断必须据此把该目录及其所有祖先排除，否则会把仍有内容的目录当成空目录删掉
  std::function<void(const std::wstring&)> onDirIncomplete;
};

// 显式栈遍历：不跟随重解析点（junction / 符号链接 / 云盘占位文件）——跟随的话同一份文件会以两条路径出现，
// 顺着链接绕圈还会扫出成百上千条幽灵记录，删「副本」时可能把保留那份一起删掉；读取云占位文件还会触发下载。
// 单个目录枚举失败只跳过它自己，不中断整棵树。
void walkTree(const std::wstring& root, bool recursive, std::atomic<bool>* cancel,
              const WalkCallbacks& callbacks, WalkStats* stats) {
  std::vector<std::wstring> stack{root};
  while (!stack.empty()) {
    if (cancel && cancel->load()) break;
    std::wstring dir = stack.back();
    stack.pop_back();
    ++stats->visitedDirs;
    if (callbacks.onDir) callbacks.onDir(dir);

    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileExW((withLongPath(dir) + L"\\*").c_str(), FindExInfoBasic, &data,
                                     FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (handle == INVALID_HANDLE_VALUE) {
      ++stats->skippedDirs;
      if (callbacks.onDirIncomplete) callbacks.onDirIncomplete(dir);
      continue;
    }
    do {
      if (data.cFileName[0] == L'.' &&
          (data.cFileName[1] == 0 ||
           (data.cFileName[1] == L'.' && data.cFileName[2] == 0))) {
        continue;
      }
      if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        // 符号链接 / junction / 云端占位文件：内容未知或读它就会触发下载，统一跳过并标记目录不完整
        ++stats->skippedLinks;
        if (callbacks.onDirIncomplete) callbacks.onDirIncomplete(dir);
        continue;
      }
      std::wstring full = dir + L"\\" + data.cFileName;
      if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        // 系统目录（Windows / $RECYCLE.BIN / System Volume Information）默认不深入，
        // 但里面可能有内容，父目录不能因此被当成空目录
        if (recursive && !(data.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM)) stack.push_back(full);
        if (recursive && (data.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) && callbacks.onDirIncomplete) {
          callbacks.onDirIncomplete(dir);
        }
        continue;
      }
      if (callbacks.onFile) callbacks.onFile(full, data);
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
  }
}

// 递归/单层枚举文件，最后按路径排序去重
void enumerateFiles(const std::vector<std::wstring>& dirs, bool recursive,
                    const std::set<std::wstring>& allowed, const std::set<std::wstring>& excluded,
                    std::atomic<bool>* cancel, std::vector<FileRec>* out, WalkStats* stats) {
  for (const auto& dir : dirs) {
    if (cancel && cancel->load()) break;
    if (GetFileAttributesW(withLongPath(dir).c_str()) == INVALID_FILE_ATTRIBUTES) {
      ++stats->skippedDirs;
      continue;
    }
    WalkCallbacks callbacks;
    callbacks.onFile = [&](const std::wstring& path, const WIN32_FIND_DATAW& data) {
      std::wstring ext = L"." + qy::fileExtension(path);
      if (!allowed.empty() && allowed.count(ext) == 0) return;
      if (!excluded.empty() && excluded.count(ext) > 0) return;
      FileRec rec;
      if (!fillFromFind(path, data, &rec)) return;
      out->push_back(std::move(rec));
    };
    walkTree(dir, recursive, cancel, callbacks, stats);
  }

  // 多目录相互包含、或同一目录被重复选择时，同一路径会出现两次，
  // 不去重就会被当成「内容完全相同的两个文件」直接建议删除
  std::sort(out->begin(), out->end(),
            [](const FileRec& left, const FileRec& right) { return left.path < right.path; });
  out->erase(std::unique(out->begin(), out->end(),
                         [](const FileRec& left, const FileRec& right) {
                           return _wcsicmp(left.path.c_str(), right.path.c_str()) == 0;
                         }),
             out->end());
}

// 用户的目录输入可能是相对路径、".."、正斜杠或带引号：统一整理成规范化的绝对路径，
// 否则 withLongPath 拼出来的 \\?\photos 这类非法长路径会让扫描静默扫出 0 个文件
std::wstring normalizeDirInput(const std::wstring& raw) {
  std::wstring path = raw;
  std::replace(path.begin(), path.end(), L'/', L'\\');
  while (path.size() > 3 && path.back() == L'\\') path.pop_back();
  if (path.size() == 2 && path[1] == L':') path.push_back(L'\\');
  if (path.empty()) return path;
  DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
  if (needed == 0) return path;
  std::vector<wchar_t> buffer(static_cast<size_t>(needed) + 1, L'\0');
  DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(),
                                  nullptr);
  if (length == 0 || length >= buffer.size()) return path;
  std::wstring result(buffer.data(), length);
  while (result.size() > 3 && result.back() == L'\\') result.pop_back();
  if (result.size() == 2 && result[1] == L':') result.push_back(L'\\');
  return result;
}

// 删除前复核：目录整棵子树里没有任何文件、没有被跳过的链接/云文件/系统目录、也没有打不开的目录，
// 才允许当作空文件夹删除。防止两种情况：
//  1) 扫描之后、删除之前目录里又写进了文件；
//  2) 目录里本来就有枚举不到的内容（无权限子目录、junction、OneDrive 在线占位文件、SYSTEM 子目录），
//     回收站模式下 IFileOperation 会把它们连目录一起整棵移走。
bool folderProvablyEmpty(const std::wstring& root) {
  WalkStats stats;
  WalkCallbacks callbacks;
  bool hasEntry = false;
  bool unknown = false;
  // 一旦发现文件或无法确认的内容就通过 cancel 标志让遍历尽快收手：
  // 万一误传进来一个很大的非空目录，不必把整棵子树跑完才能给出结论
  std::atomic<bool> stop{false};
  callbacks.onFile = [&](const std::wstring&, const WIN32_FIND_DATAW&) {
    hasEntry = true;
    stop = true;
  };
  callbacks.onDirIncomplete = [&](const std::wstring&) {
    unknown = true;
    stop = true;
  };
  walkTree(root, true, &stop, callbacks, &stats);
  return !hasEntry && !unknown;
}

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

// 8 段 × 8 位的分段索引：两个哈希的总距离 ≤ 10 时，由鸽巢原理至少有 1 段
// 的不同位数 ≤ 1（8 段各 ≥2 位就至少 16 位）。因此每段只需查「原值 + 单 bit 翻转」
// 共 9 个桶，就能覆盖所有可能相邻的候选，把 O(n²) 降到近似线性，且不漏检。
const int kSegments = 8;

class SegmentIndex {
 public:
  void add(int id, const std::vector<uint64_t>& hashes) {
    for (uint64_t hash : hashes) {
      for (int segment = 0; segment < kSegments; ++segment) {
        buckets_[segment][byteAt(hash, segment)].push_back(id);
      }
    }
  }

  void collect(uint64_t hash, std::vector<int>* out, std::vector<uint32_t>* marks,
               uint32_t stamp) const {
    for (int segment = 0; segment < kSegments; ++segment) {
      uint8_t base = byteAt(hash, segment);
      appendBucket(segment, base, out, marks, stamp);
      for (int bit = 0; bit < 8; ++bit) {
        appendBucket(segment, static_cast<uint8_t>(base ^ (1u << bit)), out, marks, stamp);
      }
    }
  }

 private:
  static uint8_t byteAt(uint64_t hash, int segment) {
    return static_cast<uint8_t>((hash >> (segment * 8)) & 0xFFu);
  }

  void appendBucket(int segment, uint8_t key, std::vector<int>* out, std::vector<uint32_t>* marks,
                    uint32_t stamp) const {
    auto it = buckets_[segment].find(key);
    if (it == buckets_[segment].end()) return;
    for (int id : it->second) {
      if ((*marks)[id] == stamp) continue;
      (*marks)[id] = stamp;
      out->push_back(id);
    }
  }

  std::unordered_map<uint8_t, std::vector<int>> buckets_[kSegments];
};

/* --------------------------------------------------------------- 哈希缓存 */

const uint16_t kCacheVersion = 2;
const char kCacheMagic[4] = {'D', 'D', 'H', 'C'};

struct CacheEntry {
  uint64_t size = 0;
  uint64_t mtime = 0;
  int width = 0;
  int height = 0;
  double duration = 0;
  double fps = 0;
  std::vector<uint64_t> hashes;
  std::string md5;
  std::string sample;
};

void putU16(std::string& out, uint16_t value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void putU32(std::string& out, uint32_t value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void putU64(std::string& out, uint64_t value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void putI32(std::string& out, int32_t value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void putF64(std::string& out, double value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

struct CacheReader {
  const std::string& data;
  size_t pos = 0;
  bool ok = true;

  template <typename T>
  T take() {
    T value{};
    if (!ok || pos + sizeof(T) > data.size()) {
      ok = false;
      return value;
    }
    std::memcpy(&value, data.data() + pos, sizeof(T));
    pos += sizeof(T);
    return value;
  }

  std::string bytes(size_t count) {
    if (!ok || count > data.size() - pos) {
      ok = false;
      return std::string();
    }
    std::string out(data.data() + pos, count);
    pos += count;
    return out;
  }
};

// key = 模式字符 + 路径，避免同一文件在图片/视频/文件三种模式下互相污染
std::wstring cacheKey(char kind, const std::wstring& path) {
  std::wstring key(1, static_cast<wchar_t>(kind));
  key += path;
  return key;
}

// 按「路径 + 大小 + 修改时间」复用上次算好的哈希：同一目录二次扫描几乎只剩枚举耗时。
// 文件被替换时大小或 mtime 必然变化，缓存的指纹会自动失效。
class HashCache {
 public:
  explicit HashCache(std::wstring path) : path_(std::move(path)) {}

  void load() {
    std::string data = qy::readTextFile(path_);
    if (data.size() < 10) return;
    if (std::memcmp(data.data(), kCacheMagic, 4) != 0) return;

    CacheReader reader{data};
    reader.pos = 4;
    if (reader.take<uint16_t>() != kCacheVersion) return;
    uint32_t count = reader.take<uint32_t>();
    if (!reader.ok) return;
    // 条目数上限只是防御损坏的计数：超量或中途损坏都保留已经完整解析出来的前缀条目，
    // 并标脏让这次扫描结束时重写成一份干净的文件（每条都是校验完整后才插入的，半截数据不会进来）
    uint32_t limit = count > 2000000u ? 2000000u : count;
    if (count > 2000000u) dirty_ = true;
    bool damaged = false;

    for (uint32_t i = 0; i < limit && reader.ok; ++i) {
      uint8_t kind = reader.take<uint8_t>();
      uint32_t pathLength = reader.take<uint32_t>();
      if (pathLength > 32768u) {
        reader.ok = false;
        break;
      }
      std::string pathBytes = reader.bytes(pathLength);
      CacheEntry entry;
      entry.size = reader.take<uint64_t>();
      entry.mtime = reader.take<uint64_t>();
      entry.width = reader.take<int32_t>();
      entry.height = reader.take<int32_t>();
      entry.duration = reader.take<double>();
      entry.fps = reader.take<double>();
      uint32_t hashCount = reader.take<uint32_t>();
      if (hashCount > 64u) {
        reader.ok = false;
        break;
      }
      entry.hashes.resize(hashCount);
      for (uint32_t h = 0; h < hashCount && reader.ok; ++h) entry.hashes[h] = reader.take<uint64_t>();
      uint16_t md5Length = reader.take<uint16_t>();
      if (md5Length > 64u) {
        reader.ok = false;
        break;
      }
      entry.md5 = reader.bytes(md5Length);
      uint16_t sampleLength = reader.take<uint16_t>();
      if (sampleLength > 64u) {
        reader.ok = false;
        break;
      }
      entry.sample = reader.bytes(sampleLength);
      if (!reader.ok) break;
      entries_[cacheKey(static_cast<char>(kind), qy::toWide(pathBytes))] = std::move(entry);
    }
    if (!reader.ok) damaged = true;
    if (damaged) dirty_ = true;
  }

  const CacheEntry* find(const std::wstring& path, char kind, uint64_t size,
                         uint64_t mtime) const {
    auto it = entries_.find(cacheKey(kind, path));
    if (it == entries_.end()) return nullptr;
    if (it->second.size != size || it->second.mtime != mtime) return nullptr;
    return &it->second;
  }

  void put(const std::wstring& path, char kind, const CacheEntry& entry) {
    std::wstring key = cacheKey(kind, path);
    auto it = entries_.find(key);
    // 内容没变的条目不算脏：否则每次扫描都会把整份缓存重写一遍
    if (it != entries_.end() && sameEntry(it->second, entry)) return;
    entries_[key] = entry;
    dirty_ = true;
  }

  // 扫描结束按本次范围淘汰失效项：文件被删除/改名/被改写的缓存条目不该一直躺在磁盘上
  void prune(const std::vector<std::wstring>& roots) {
    for (auto it = entries_.begin(); it != entries_.end();) {
      std::wstring path = it->first.size() > 1 ? it->first.substr(1) : std::wstring();
      bool inScope = false;
      for (const auto& root : roots) {
        if (_wcsicmp(path.c_str(), root.c_str()) == 0 || isUnderPath(path, root)) {
          inScope = true;
          break;
        }
      }
      if (!inScope) {
        ++it;
        continue;
      }
      WIN32_FILE_ATTRIBUTE_DATA info{};
      if (!GetFileAttributesExW(withLongPath(path).c_str(), GetFileExInfoStandard, &info) ||
          (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        it = entries_.erase(it);
        dirty_ = true;
        continue;
      }
      uint64_t size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
      uint64_t mtime = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
                       info.ftLastWriteTime.dwLowDateTime;
      if (size != it->second.size || mtime != it->second.mtime) {
        it = entries_.erase(it);
        dirty_ = true;
        continue;
      }
      ++it;
    }
  }

  void save() {
    if (!dirty_) return;
    std::string out;
    out.reserve(entries_.size() * 80 + 16);
    out.append(kCacheMagic, 4);
    putU16(out, kCacheVersion);
    putU32(out, static_cast<uint32_t>(entries_.size()));
    for (const auto& pair : entries_) {
      const std::wstring& key = pair.first;
      const CacheEntry& entry = pair.second;
      if (key.size() < 2) continue;
      uint8_t kind = static_cast<uint8_t>(key.front());
      std::string pathBytes = qy::toUtf8(key.substr(1));
      out.push_back(static_cast<char>(kind));
      putU32(out, static_cast<uint32_t>(pathBytes.size()));
      out.append(pathBytes);
      putU64(out, entry.size);
      putU64(out, entry.mtime);
      putI32(out, entry.width);
      putI32(out, entry.height);
      putF64(out, entry.duration);
      putF64(out, entry.fps);
      putU32(out, static_cast<uint32_t>(entry.hashes.size()));
      for (uint64_t hash : entry.hashes) putU64(out, hash);
      putU16(out, static_cast<uint16_t>(entry.md5.size()));
      out.append(entry.md5);
      putU16(out, static_cast<uint16_t>(entry.sample.size()));
      out.append(entry.sample);
    }
    qy::writeTextFile(path_, out);  // 内部先写 .tmp 再原子替换
  }

 private:
  static bool sameEntry(const CacheEntry& left, const CacheEntry& right) {
    return left.size == right.size && left.mtime == right.mtime && left.width == right.width &&
           left.height == right.height && left.duration == right.duration && left.fps == right.fps &&
           left.hashes == right.hashes && left.md5 == right.md5 && left.sample == right.sample;
  }

  std::wstring path_;
  bool dirty_ = false;
  std::map<std::wstring, CacheEntry> entries_;
};

/* ------------------------------------------------------------ 距离与预筛 */

// 两张图（可能多帧）的最小汉明距离：任一对帧足够接近就算相似
int imageDistance(const FileRec& left, const FileRec& right) {
  int best = 64;
  for (uint64_t a : left.hashes) {
    for (uint64_t b : right.hashes) {
      int distance = hamming64(a, b);
      if (distance < best) best = distance;
      if (best == 0) return 0;
    }
  }
  return best;
}

// 单向平均最小帧距离。required 用来做严格上界提前退出：
// 剩余帧即使全部 0 距离也拉不回门槛，直接判为不相似（不会产生漏检）。
// closeFrames 统计有多少帧在对方帧里找到了距离 ≤ required 的近邻，供二次校验用。
double averageMinDistance(const std::vector<uint64_t>& from, const std::vector<uint64_t>& to,
                          double required, int* closeFrames) {
  if (from.empty()) {
    if (closeFrames) *closeFrames = 0;
    return 64.0;
  }
  double sum = 0;
  int close = 0;
  for (size_t i = 0; i < from.size(); ++i) {
    int minimum = 64;
    for (uint64_t other : to) {
      int distance = hamming64(from[i], other);
      if (distance < minimum) minimum = distance;
    }
    if (static_cast<double>(minimum) <= required) ++close;
    sum += minimum;
    if (sum > required * static_cast<double>(from.size())) {
      if (closeFrames) *closeFrames = close;
      return 64.0;
    }
  }
  if (closeFrames) *closeFrames = close;
  return sum / static_cast<double>(from.size());
}

// 视频二次校验：平均最小帧距离达标后，还要求取平均距离更小的那一侧里
// 至少一半的帧都能在对方找到够近的帧，避免个别静止/黑屏帧把平均值硬拉下来造成误判
bool videoPairSimilar(const FileRec& left, const FileRec& right, double required) {
  int closeAB = 0;
  int closeBA = 0;
  double ab = averageMinDistance(left.hashes, right.hashes, required, &closeAB);
  double ba = averageMinDistance(right.hashes, left.hashes, required, &closeBA);
  double distance = std::min(ab, ba);
  if (distance > required) return false;
  const bool useAB = ab <= ba;
  const int close = useAB ? closeAB : closeBA;
  const size_t total = useAB ? left.hashes.size() : right.hashes.size();
  if (total == 0) return false;
  return static_cast<size_t>(close) * 2 >= total;
}

// 时长差超过 10%+1 秒、或宽高比差超过 15% 的视频几乎不可能互为副本，先排掉省掉 25 次汉明
bool videoAttributesCompatible(const FileRec& left, const FileRec& right) {
  if (left.duration > 0.05 && right.duration > 0.05) {
    double longer = std::max(left.duration, right.duration);
    double shorter = std::min(left.duration, right.duration);
    if (longer - shorter > 0.10 * longer + 1.0) return false;
  }
  if (left.width > 0 && left.height > 0 && right.width > 0 && right.height > 0) {
    double ratioLeft = static_cast<double>(left.width) / left.height;
    double ratioRight = static_cast<double>(right.width) / right.height;
    double bigger = std::max(ratioLeft, ratioRight);
    if (bigger > 0 && std::fabs(ratioLeft - ratioRight) / bigger > 0.15) return false;
  }
  // 同一段视频重新编码体积一般不会差 4 倍以上；差太多基本是两条不同的片子，
  // 直接跳过可以省掉 25 次汉明计算（门槛放宽到这个量级是为了不误杀转码
  if (left.size > 0 && right.size > 0) {
    double bigger = static_cast<double>(std::max(left.size, right.size));
    double smaller = static_cast<double>(std::min(left.size, right.size));
    if (smaller > 0 && bigger / smaller > 4.0) return false;
  }
  return true;
}

/* --------------------------------------------------------- 文件身份识别 */

// 硬链接会让同一份文件以多个路径出现：判成「重复」没问题，但删掉一个并不会释放空间。
// 用卷序列号 + 文件索引判断两个路径是不是同一份物理文件
struct FileIdentity {
  DWORD volume = 0;
  DWORD indexHigh = 0;
  DWORD indexLow = 0;
  bool ok = false;
};

FileIdentity fileIdentity(const std::wstring& path) {
  FileIdentity identity;
  HANDLE handle = CreateFileW(withLongPath(path).c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return identity;
  BY_HANDLE_FILE_INFORMATION info{};
  if (GetFileInformationByHandle(handle, &info)) {
    identity.volume = info.dwVolumeSerialNumber;
    identity.indexHigh = info.nFileIndexHigh;
    identity.indexLow = info.nFileIndexLow;
    identity.ok = true;
  }
  CloseHandle(handle);
  return identity;
}

bool samePhysicalFile(const FileIdentity& left, const FileIdentity& right) {
  return left.ok && right.ok && left.volume == right.volume && left.indexHigh == right.indexHigh &&
         left.indexLow == right.indexLow;
}

// 解析到最终路径（把 junction / 8.3 短名 / subst 盘符等别名解开）。
// 和卷序列号+文件索引不同：同一份数据真正的硬链接最终路径不同，而「同一路径的另一种写法」最终路径相同——
// 后者删掉任意一条都会删掉唯一那份文件，绝不能当成重复副本建议删除。
std::wstring finalPathOf(const std::wstring& path) {
  const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
  HANDLE handle = CreateFileW(withLongPath(path).c_str(), FILE_READ_ATTRIBUTES, share, nullptr,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  // 权限受限时退回 0 访问权限再试一次（查最终路径只需要能打开句柄，不需要读数据）
  if (handle == INVALID_HANDLE_VALUE) {
    handle = CreateFileW(withLongPath(path).c_str(), 0, share, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  }
  if (handle == INVALID_HANDLE_VALUE) return std::wstring();
  std::vector<wchar_t> buffer(1024, L'\0');
  DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(),
                                           static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED);
  CloseHandle(handle);
  if (length == 0 || length >= buffer.size()) return std::wstring();
  return std::wstring(buffer.data(), length);
}

/* --------------------------------------------------------- 解码并发闸门 */

// WIC 是整图解码：一张 100MP 的图在内存里约 300MB，16 个线程同时解就会顶到内存上限。
// 大图单独限流，普通图片仍然全速并行
class Gauge {
 public:
  explicit Gauge(int limit) : limit_(limit) {}

  void acquire() {
    while (true) {
      int current = count_.load();
      if (current < limit_ && count_.compare_exchange_weak(current, current + 1)) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
  }

  void release() { count_.fetch_sub(1); }

 private:
  int limit_;
  std::atomic<int> count_{0};
};

/* ------------------------------------------------------------ 回收站删除 */

struct RecycleOutcome {
  bool available = false;  // IFileOperation 是否创建成功
  bool aborted = false;    // 用户/系统是否中止了整批操作
  std::vector<std::wstring> overflow;  // 路径过长被 Shell 拒收，需要走永久删除
};

RecycleOutcome moveToRecycleBin(const std::vector<std::wstring>& paths) {
  RecycleOutcome outcome;
  IFileOperation* operation = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER,
                              IID_IFileOperation, reinterpret_cast<void**>(&operation))) ||
      !operation) {
    return outcome;
  }
  outcome.available = true;

  // FOF_ALLOWUNDO 是关键：没有它 DeleteItem 会直接永久删除
  operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT);

  for (const auto& path : paths) {
    // Shell 的解析接口不接受 \\?\ 前缀，超过 MAX_PATH 的路径必然失败；
    // 这类条目先挑出来，交给后面的永久删除，避免整批进回收站操作被拖坏。
    if (path.size() >= MAX_PATH - 12) {
      outcome.overflow.push_back(path);
      continue;
    }
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem,
                                           reinterpret_cast<void**>(&item))) ||
        !item) {
      outcome.overflow.push_back(path);  // 不存在的路径也会走到这里，后面按存在性报失败
      continue;
    }
    operation->DeleteItem(item, nullptr);
    item->Release();
  }

  if (SUCCEEDED(operation->PerformOperations())) {
    BOOL aborted = FALSE;
    operation->GetAnyOperationsAborted(&aborted);
    outcome.aborted = aborted != FALSE;
  }
  operation->Release();
  return outcome;
}

bool pathStillExists(const std::wstring& path) {
  if (GetFileAttributesW(withLongPath(path).c_str()) != INVALID_FILE_ATTRIBUTES) return true;
  // 只有明确「找不到」才算已删除；无权限等其它错误说明路径还在，按失败上报而不是谎报已删
  DWORD error = GetLastError();
  return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND &&
         error != ERROR_INVALID_NAME && error != ERROR_INVALID_DRIVE;
}

// 直接删除单个文件/空目录（走长路径形式），失败时把原因写进 message
bool deletePermanently(const std::wstring& path, const std::wstring& kind, std::string* message) {
  std::wstring longPath = withLongPath(path);
  if (kind == L"folder") {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    bool exists = GetFileAttributesExW(longPath.c_str(), GetFileExInfoStandard, &info) != FALSE;
    if (!exists) {
      *message = "文件夹不存在";
      return false;
    }
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
      *message = "不是文件夹";
      return false;
    }
    if (hasChildren(longPath)) {
      *message = "文件夹不为空";
      return false;
    }
    if (RemoveDirectoryW(longPath.c_str())) return true;
    *message = "删除失败（可能被占用）";
    return false;
  }

  if (DeleteFileW(longPath.c_str())) return true;
  DWORD error = GetLastError();
  // 只读文件用普通 DeleteFile 删不掉，去掉只读属性再试一次
  if (error == ERROR_ACCESS_DENIED) {
    SetFileAttributesW(longPath.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(longPath.c_str())) return true;
    error = GetLastError();
  }
  *message = error == ERROR_FILE_NOT_FOUND ? "文件不存在" : "删除失败（可能被占用）";
  return false;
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
  std::string mode = args.strAt("mode", "image");
  if (mode != "image" && mode != "video" && mode != "file" && mode != "empty_folder") mode = "file";
  const bool recursive = args.boolAt("recursive", config_->current().recursive);
  Config config = config_->current();
  // 入口再钳一次：图片阈值的分段索引只在 0-15 时保证不漏检，视频阈值上限 10，不能只靠前端滑块
  const int threshold = std::max(
      0, std::min(15, static_cast<int>(args.numAt("threshold", config.imageThreshold))));
  const int videoThreshold = std::max(
      0, std::min(10, static_cast<int>(args.numAt("videoThreshold", config.videoThreshold))));

  std::vector<std::wstring> dirs;
  if (const Json* list = args.find("dirs"); list && list->isArray()) {
    for (const Json& item : list->items()) {
      if (item.isString() && !item.str().empty()) {
        std::wstring dir = normalizeDirInput(qy::toWide(item.str()));
        if (!dir.empty()) dirs.push_back(dir);
      }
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
  dirs = pruneDirs(dirs);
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
    WalkStats walkStats;
    for (const auto& dir : dirs) {
      if (cancel && cancel->load()) break;
      if (GetFileAttributesW(withLongPath(dir).c_str()) == INVALID_FILE_ATTRIBUTES) continue;

      // 不能只看目录当前是否为空：A\B\C 里 C 为空时，B 此刻并不空，但删掉 C 后 B 也空了。
      // 所以要按“自底向上”推算——目录没有文件、且它的子目录都算空，它才算空。
      std::vector<std::wstring> allDirs;
      std::map<std::wstring, bool> hasFile;
      std::set<std::wstring> incomplete;  // 打不开 / 含被跳过的链接、云文件、系统目录的目录
      WalkCallbacks callbacks;
      callbacks.onDir = [&](const std::wstring& path) {
        allDirs.push_back(path);
        ++scanned;
        if (scanned % 8 == 0) {
          double value = 0.95 * scanned / (scanned + 40.0);
          report(value, "正在扫描: " + qy::toUtf8(qy::fileName(path)) + "...");
        }
      };
      callbacks.onFile = [&](const std::wstring& path, const WIN32_FIND_DATAW&) {
        hasFile[qy::parentDir(path)] = true;
      };
      callbacks.onDirIncomplete = [&](const std::wstring& path) { incomplete.insert(path); };
      // 判断“是否为空”必须看整棵子树，所以递归扫描；列出来时再按用户是否勾选递归过滤
      walkTree(dir, true, cancel, callbacks, &walkStats);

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
        // 目录本身打不开，或者里面有被跳过的链接/云文件/系统目录：内容未知，不能证明为空
        bool empty = !hasFile[path] && incomplete.count(path) == 0;
        if (empty) {
          for (const auto& child : children[path]) {
            if (!isEmpty[child]) {
              empty = false;
              break;
            }
          }
        }
        isEmpty[path] = empty;
        // 根目录本身不列出来，避免用户把整个扫描目录删掉；
        // 不递归时只列直接子目录（更深的交给「递归扫描」）
        if (empty && path != dir) {
          if (!recursive && _wcsicmp(qy::parentDir(path).c_str(), dir.c_str()) != 0) continue;
          folders.push_back(path);
        }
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

    const bool folderCancelled = cancel && cancel->load();
    std::string entry = "\n" + std::string(60, '=') + "\n扫描时间: " + localStamp() + "\n" +
                        "扫描类型: 空文件夹\n扫描目录: " + dirsText + "\n空文件夹数量: " +
                        std::to_string(folders.size()) + "\n";
    if (folderCancelled) entry += "（扫描已被用户取消，结果不完整）\n";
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
    result.set("cancelled", folderCancelled);
    result.set("skippedLinks", walkStats.skippedLinks);
    result.set("totalFiles", static_cast<int>(folders.size()));
    report(1.0, folderCancelled ? "已取消扫描（结果不完整）"
                                : "发现 " + std::to_string(folders.size()) + " 个空文件夹");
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

  std::vector<FileRec> records;
  WalkStats walkStats;
  const int minSize =
      std::max(0, static_cast<int>(args.numAt("minSize", config.minFileSize)));
  enumerateFiles(dirs, recursive, allowed, excluded, cancel, &records, &walkStats);
  if (minSize > 0) {
    records.erase(std::remove_if(records.begin(), records.end(),
                                 [minSize](const FileRec& rec) {
                                   return rec.size < static_cast<uint64_t>(minSize);
                                 }),
                  records.end());
  }
  result.set("skippedDirs", walkStats.skippedDirs);
  result.set("skippedLinks", walkStats.skippedLinks);
  if (records.empty()) {
    result.set("groups", Json::array());
    result.set("totalFiles", 0);
    result.set("skipped", 0);
    result.set("cancelled", cancel && cancel->load());
    report(1.0, "没有找到可扫描的文件");
    return result;
  }

  const int total = static_cast<int>(records.size());
  report(0.0, "找到 " + std::to_string(total) + " 个文件，正在分析...");

  HashCache cache(qy::joinPath(appRoot_, L"hash_cache.bin"));
  cache.load();

  /* ------------------------------------------------------------ 重复文件 */
  if (!imageMode && !videoMode) {
    // 读不到元信息的文件在枚举阶段就被排除了，这里只做缓存回填
    std::vector<int> statOk;
    for (size_t i = 0; i < records.size(); ++i) {
      statOk.push_back(static_cast<int>(i));
      if (const CacheEntry* hit = cache.find(records[i].path, 'f', records[i].size,
                                             records[i].modifiedTicks)) {
        records[i].sample = hit->sample;
        records[i].md5 = hit->md5;
      }
    }

    // 第一步：按大小分组，同尺寸的才需要进一步确认
    std::map<uint64_t, std::vector<int>> sizeGroups;
    for (int index : statOk) sizeGroups[records[index].size].push_back(index);

    std::vector<int> toSample;
    for (const auto& group : sizeGroups) {
      if (group.second.size() > 1) {
        for (int index : group.second) {
          if (records[index].sample.empty()) toSample.push_back(index);
        }
      }
    }
    report(0.10, "按大小预筛，需要采样 " + std::to_string(toSample.size()) + " 个文件...");

    if (!toSample.empty()) {
      std::atomic<size_t> next{0};
      std::atomic<int> done{0};
      std::vector<std::thread> pool;
      int workers = workerCount(16);
      for (int t = 0; t < workers; ++t) {
        pool.emplace_back([&]() {
          CoInitializeEx(nullptr, COINIT_MULTITHREADED);
          while (true) {
            size_t slot = next.fetch_add(1);
            if (slot >= toSample.size()) break;
            if (cancel && cancel->load()) break;
            int index = toSample[slot];
            records[index].sample = sampleDigest(records[index].path, records[index].size);
            int count = ++done;
            if (count % 64 == 0 || count == static_cast<int>(toSample.size())) {
              report(0.10 + 0.35 * count / static_cast<double>(toSample.size()),
                     "正在采样: " + std::to_string(count) + "/" +
                         std::to_string(toSample.size()));
            }
          }
          CoUninitialize();
        });
      }
      for (auto& thread : pool) thread.join();
    }

    // 采样打不开的文件（被占用/无权限）以前会被静默跳过，用户完全看不到漏检，
    // 这里统计出来放进结果里提示
    int unreadable = 0;
    for (int index : toSample) {
      if (records[index].sample.empty()) ++unreadable;
    }

    // 第二步：大小 + 采样都相同的才值得算全文 MD5
    std::map<std::pair<uint64_t, std::string>, std::vector<int>> sampleGroups;
    for (const auto& group : sizeGroups) {
      if (group.second.size() < 2) continue;
      for (int index : group.second) {
        if (records[index].sample.empty()) continue;
        sampleGroups[{records[index].size, records[index].sample}].push_back(index);
      }
    }

    std::vector<int> toHash;
    for (const auto& group : sampleGroups) {
      if (group.second.size() < 2) continue;
      for (int index : group.second) {
        if (records[index].md5.empty()) toHash.push_back(index);
      }
    }
    report(0.45, "需要全文校验 " + std::to_string(toHash.size()) + " 个文件...");

    if (!toHash.empty()) {
      std::atomic<size_t> next{0};
      std::atomic<int> done{0};
      std::vector<std::thread> pool;
      int workers = workerCount(16);
      for (int t = 0; t < workers; ++t) {
        pool.emplace_back([&]() {
          CoInitializeEx(nullptr, COINIT_MULTITHREADED);
          while (true) {
            size_t slot = next.fetch_add(1);
            if (slot >= toHash.size()) break;
            if (cancel && cancel->load()) break;
            int index = toHash[slot];
            records[index].md5 = md5File(records[index].path);
            int count = ++done;
            if (count % 32 == 0 || count == static_cast<int>(toHash.size())) {
              report(0.45 + 0.50 * count / static_cast<double>(toHash.size()),
                     "正在校验文件: " + std::to_string(count) + "/" + std::to_string(toHash.size()));
            }
          }
          CoUninitialize();
        });
      }
      for (auto& thread : pool) thread.join();
    }

    std::map<std::string, std::vector<int>> md5Groups;
    for (const auto& group : sampleGroups) {
      if (group.second.size() < 2) continue;
      for (int index : group.second) {
        if (records[index].md5.empty()) continue;
        md5Groups[records[index].md5].push_back(index);
      }
    }

    std::vector<Json> groups;
    int hardlinkDups = 0;
    for (auto& group : md5Groups) {
      if (group.second.size() < 2) continue;
      // 与图片/视频模式保持一致：保留创建时间最早的那份
      int keep = representativeIndex(group.second, records);
      FileIdentity keepIdentity = fileIdentity(records[keep].path);
      std::wstring keepFinal = finalPathOf(records[keep].path);
      Json dups = Json::array();
      double reclaim = 0;
      for (int index : group.second) {
        if (index == keep) continue;
        bool hardlink = samePhysicalFile(keepIdentity, fileIdentity(records[index].path));
        if (hardlink) {
          // 最终路径相同 = 同一目录项的另一条写法（junction / 8.3 短名 / subst 盘符）；
          // 删任意一条都会删掉唯一那份文件，既不是副本也不是真硬链接，直接忽略
          std::wstring dupFinal = finalPathOf(records[index].path);
          if (!keepFinal.empty() && _wcsicmp(keepFinal.c_str(), dupFinal.c_str()) == 0) continue;
        }
        Json dup = entryJson(records[index]);
        if (hardlink) {
          dup.set("hardlink", true);
          ++hardlinkDups;
        } else {
          reclaim += static_cast<double>(records[index].size);
        }
        dups.push(dup);
      }
      // 过滤完别名后一个副本都不剩：这一组只是同一文件的两种写法，不算重复
      if (dups.items().empty()) continue;
      Json item = Json::object();
      item.set("keep", entryJson(records[keep]));
      item.set("dups", dups);
      item.set("reclaim", reclaim);
      groups.push_back(item);
    }
    std::sort(groups.begin(), groups.end(), [](const Json& left, const Json& right) {
      return left.numAt("reclaim") > right.numAt("reclaim");
    });

    // 只把成功算出的摘要写回缓存，失败的（文件被占用/读不了）留待下次重试
    for (size_t i = 0; i < records.size(); ++i) {
      if (records[i].md5.empty()) continue;
      CacheEntry entry;
      entry.size = records[i].size;
      entry.mtime = records[i].modifiedTicks;
      entry.md5 = records[i].md5;
      entry.sample = records[i].sample;
      cache.put(records[i].path, 'f', entry);
    }

    std::string dirsText;
    for (const auto& dir : dirs) {
      if (!dirsText.empty()) dirsText += "; ";
      dirsText += qy::toUtf8(dir);
    }
    double totalSize = 0;
    for (const auto& group : groups) {
      for (const Json& dup : group.find("dups")->items()) {
        if (dup.boolAt("hardlink", false)) continue;
        totalSize += dup.numAt("size");
      }
    }
    int duplicateCount = 0;
    for (const auto& group : groups) duplicateCount += static_cast<int>(group.find("dups")->items().size());
    const bool fileCancelled = cancel && cancel->load();
    std::string entry = "\n" + std::string(60, '=') + "\n扫描时间: " + localStamp() +
            "\n扫描类型: 文件\n扫描目录: " + dirsText + "\n总文件数: " + std::to_string(total) +
            "\n重复组数: " + std::to_string(groups.size()) + "\n重复文件数: " +
            std::to_string(duplicateCount) + "\n可释放空间: " + formatSize(totalSize) + "\n";
    if (fileCancelled) entry += "（扫描已被用户取消，结果不完整）\n";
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
    if (unreadable > 0) {
      entry += "\n另有 " + std::to_string(unreadable) + " 个文件无法读取（被占用或无权限），已跳过\n";
    }
    appendLogEntry(entry);

    cache.prune(dirs);
    cache.save();

    result.set("groups", buildGroupsJson(groups));
    result.set("totalFiles", total);
    result.set("skipped", unreadable);
    result.set("hardlinkDups", hardlinkDups);
    result.set("cancelled", fileCancelled);
    report(1.0, fileCancelled
                    ? "已取消扫描（结果不完整）"
                    : "发现 " + std::to_string(groups.size()) + " 组重复文件" +
                          (hardlinkDups > 0 ? "（其中 " + std::to_string(hardlinkDups) +
                                                  " 个是同一文件的硬链接，删除不释放空间）"
                                            : ""));
    return result;
  }

  /* --------------------------------------------------------- 图片 / 视频 */
  const char kind = imageMode ? 'i' : 'v';
  const double hashWeight = imageMode ? 0.55 : 0.65;

  int cacheHits = 0;
  std::vector<int> toHash;
  for (size_t i = 0; i < records.size(); ++i) {
    const CacheEntry* hit = cache.find(records[i].path, kind, records[i].size,
                                       records[i].modifiedTicks);
    if (hit && !hit->hashes.empty()) {
      records[i].hashes = hit->hashes;
      records[i].width = hit->width;
      records[i].height = hit->height;
      records[i].duration = hit->duration;
      records[i].fps = hit->fps;
      records[i].hashed = true;
      ++cacheHits;
      continue;
    }
    toHash.push_back(static_cast<int>(i));
  }
  if (cacheHits > 0) {
    report(0.05, "命中缓存 " + std::to_string(cacheHits) + " 个文件，跳过重复计算");
  }

  if (!toHash.empty()) {
    std::atomic<size_t> next{0};
    std::atomic<int> hashed{0};
    int workers = imageMode ? workerCount(16) : workerCount(8);
    Gauge heavyDecodes(4);  // 超过 24MB 的图按 4 路并发解，避免内存峰值叠加
    std::vector<std::thread> pool;
    for (int t = 0; t < workers; ++t) {
      pool.emplace_back([&]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (true) {
          size_t slot = next.fetch_add(1);
          if (slot >= toHash.size()) break;
          if (cancel && cancel->load()) break;
          FileRec& rec = records[toHash[slot]];
          if (imageMode) {
            std::vector<uint64_t> hashes;
            ImageMeta meta;
            int frames = 0;
            bool heavy = rec.size > (24ull << 20);
            if (heavy) heavyDecodes.acquire();
            // 动图/多页图取 3 帧，静态图只会解 1 帧
            if (imageFrameHashes(rec.path, 3, &hashes, &meta, &frames)) {
              rec.hashes = hashes;
              rec.hashed = true;
              rec.width = meta.width;
              rec.height = meta.height;
            }
            if (heavy) heavyDecodes.release();
          } else {
            std::vector<uint64_t> hashes;
            VideoInfo info;
            if (videoFrameHashes(rec.path, 5, &hashes, &info)) {
              rec.hashes = hashes;
              rec.hashed = true;
              rec.width = info.width;
              rec.height = info.height;
              rec.duration = info.duration;
              rec.fps = info.fps;
            }
          }
          int done = ++hashed;
          if (done % 8 == 0 || done == static_cast<int>(toHash.size())) {
            std::string label = imageMode ? "正在计算图片哈希: " : "正在分析视频: ";
            report(hashWeight * done / static_cast<double>(toHash.size()),
                   label + std::to_string(done) + "/" + std::to_string(toHash.size()) + " " +
                       qy::toUtf8(qy::fileName(rec.path)));
          }
        }
        CoUninitialize();
      });
    }
    for (auto& thread : pool) thread.join();
  }

  for (size_t i = 0; i < records.size(); ++i) {
    if (!records[i].hashed) continue;
    CacheEntry entry;
    entry.size = records[i].size;
    entry.mtime = records[i].modifiedTicks;
    entry.width = records[i].width;
    entry.height = records[i].height;
    entry.duration = records[i].duration;
    entry.fps = records[i].fps;
    entry.hashes = records[i].hashes;
    cache.put(records[i].path, kind, entry);
  }

  std::vector<int> valid;
  for (size_t i = 0; i < records.size(); ++i) {
    if (records[i].hashed) valid.push_back(static_cast<int>(i));
  }

  // 聚类规则：先按「指纹完全相同」聚成初始簇（簇代表取创建时间最早的那份），再做相似比较。
  // 相似比较只允许挂到已有簇的「代表」上——每个副本都必须和保留项本身足够接近，
  // 避免 A≈B、B≈C 就把与 A 并不相似的 C 链进同一组（单链接链式合并）。
  auto createdOrder = [&records](int left, int right) {
    const FileRec& a = records[left];
    const FileRec& b = records[right];
    uint64_t ta = a.createdTicks ? a.createdTicks : UINT64_MAX;
    uint64_t tb = b.createdTicks ? b.createdTicks : UINT64_MAX;
    if (ta != tb) return ta < tb;
    return a.path < b.path;
  };

  std::vector<int> rootOf(records.size(), -1);           // 簇代表 → 所属簇的最终代表
  std::map<int, std::vector<int>> members;               // 簇代表 → 簇内全部记录（含代表自己）
  std::vector<int> reps;                                 // 所有簇代表，按创建时间升序

  // 先把「指纹完全相同」的文件直接聚成一个簇，只留最早创建的那份当代表参与后续比较。
  // 否则 N 张完全相同的图会白跑 N*(N-1)/2 次距离计算，聚类结果不变。
  {
    std::map<uint64_t, std::vector<int>> exactSingle;
    std::map<std::string, std::vector<int>> exactMulti;
    for (int index : valid) {
      if (records[index].hashes.size() == 1) {
        exactSingle[records[index].hashes.front()].push_back(index);
      } else {
        std::string signature;
        for (uint64_t hash : records[index].hashes) {
          char buffer[24];
          std::snprintf(buffer, sizeof(buffer), "%016llx",
                        static_cast<unsigned long long>(hash));
          signature += buffer;
        }
        exactMulti[signature].push_back(index);
      }
    }
    auto finishBucket = [&](std::vector<int>& bucket) {
      std::sort(bucket.begin(), bucket.end(), createdOrder);
      int rep = bucket.front();
      rootOf[rep] = rep;
      members[rep] = bucket;
      reps.push_back(rep);
    };
    for (auto& bucket : exactSingle) finishBucket(bucket.second);
    for (auto& bucket : exactMulti) finishBucket(bucket.second);
    std::sort(reps.begin(), reps.end(), createdOrder);
  }

  if (imageMode) {
    // 阈值 0 时只认指纹全等，上面已经聚完，无需再比
    if (threshold > 0 && reps.size() > 1) {
      // 只把簇代表放进索引：候选返回的是代表，再按创建时间顺序决定挂到哪个簇
      SegmentIndex index;
      for (int id : reps) index.add(id, records[id].hashes);

      std::vector<uint32_t> marks(records.size(), 0);
      std::vector<int> candidates;
      uint32_t stamp = 0;
      const size_t totalReps = reps.size();
      size_t examined = 0;
      for (size_t ai = 0; ai < reps.size(); ++ai) {
        if (cancel && cancel->load()) break;
        int indexA = reps[ai];
        ++stamp;
        candidates.clear();
        for (uint64_t hash : records[indexA].hashes) {
          index.collect(hash, &candidates, &marks, stamp);
        }
        // 只与创建时间更早（排在前面）的代表比较：簇代表因此始终是最早创建的那份，与旧版保留规则一致
        int attachTo = -1;
        for (int indexB : candidates) {
          if (indexB == indexA) continue;
          if (createdOrder(indexA, indexB)) continue;  // B 比 A 晚，不能当保留项
          int root = rootOf[indexB];
          if (root < 0 || root == indexA || members[root].empty()) continue;
          if (attachTo >= 0 && !createdOrder(root, attachTo)) continue;  // 已有更早的候选
          if (imageDistance(records[indexA], records[root]) <= threshold) attachTo = root;
        }
        if (attachTo >= 0) {
          rootOf[indexA] = attachTo;
          auto& target = members[attachTo];
          auto& source = members[indexA];
          target.insert(target.end(), source.begin(), source.end());
          std::vector<int>().swap(source);
        }
        ++examined;
        if (examined % 1024 == 0) {
          double value = hashWeight + (1.0 - hashWeight - 0.05) * examined / totalReps;
          report(value, "正在比较图片: " + std::to_string(examined) + "/" +
                            std::to_string(totalReps));
        }
      }
    }
  } else {
    // 视频没有可用的分段剪枝（平均帧距离门槛太大），改用时长/比例预筛。
    // 0-10 的滑块映射到平均帧距离（位），并封顶 26：距离上限是 63，
    // 不封顶的话阈值拉满时 required 会 ≥ 64，任何通过属性预筛的视频都会被判成重复。
    const double required = std::min(static_cast<double>(videoThreshold) * 6.4, 26.0);
    const size_t totalPairs = reps.size() > 1 ? reps.size() * (reps.size() - 1) / 2 : 1;
    size_t examined = 0;
    // 只让簇代表两两比较：代表按创建时间升序，A 只会挂到更早的代表上
    for (size_t a = 1; a < reps.size(); ++a) {
      if (cancel && cancel->load()) break;
      int indexA = reps[a];
      for (size_t b = 0; b < a; ++b) {
        ++examined;
        if ((examined & 0x3FF) == 0) {
          // 响应取消，否则大集合下点取消会一直卡到循环跑完
          if (cancel && cancel->load()) break;
          double value = hashWeight + (1.0 - hashWeight - 0.05) * examined / totalPairs;
          report(value, "正在比较视频: " + std::to_string(examined) + "/" +
                            std::to_string(totalPairs));
        }
        int indexB = reps[b];
        if (rootOf[indexB] != indexB) continue;  // 已经不是簇代表（已并入更早的簇）
        const FileRec& left = records[indexA];
        const FileRec& right = records[indexB];
        if (!videoAttributesCompatible(left, right)) continue;
        if (!videoPairSimilar(left, right, required)) continue;
        rootOf[indexA] = indexB;
        auto& target = members[indexB];
        auto& source = members[indexA];
        target.insert(target.end(), source.begin(), source.end());
        std::vector<int>().swap(source);
        break;
      }
    }
  }

  std::vector<Json> groups;
  int hardlinkDups = 0;
  for (auto& bucket : members) {
    if (bucket.second.size() < 2) continue;
    // 簇代表就是最早创建的那份，直接当保留项
    int keep = bucket.first;
    FileIdentity keepIdentity = fileIdentity(records[keep].path);
    std::wstring keepFinal = finalPathOf(records[keep].path);
    Json dups = Json::array();
    double reclaim = 0;
    for (int index : bucket.second) {
      if (index == keep) continue;
      bool hardlink = samePhysicalFile(keepIdentity, fileIdentity(records[index].path));
      if (hardlink) {
        // 最终路径相同 = 同一目录项的另一条写法（junction / 8.3 短名 / subst 盘符），
        // 删任意一条都会删掉唯一那份文件，直接忽略
        std::wstring dupFinal = finalPathOf(records[index].path);
        if (!keepFinal.empty() && _wcsicmp(keepFinal.c_str(), dupFinal.c_str()) == 0) continue;
      }
      Json dup = entryJson(records[index]);
      if (hardlink) {
        dup.set("hardlink", true);
        ++hardlinkDups;
      } else {
        reclaim += static_cast<double>(records[index].size);
      }
      dups.push(dup);
    }
    if (dups.items().empty()) continue;  // 只剩别名：实际只有一份文件，不算重复组
    Json item = Json::object();
    item.set("keep", entryJson(records[keep]));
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

  const bool mediaCancelled = cancel && cancel->load();
  std::string entry = "\n" + std::string(60, '=') + "\n扫描时间: " + localStamp() +
                      "\n扫描类型: " + typeText + "\n扫描目录: " + dirsText + "\n总文件数: " +
                      std::to_string(total) + "\n重复组数: " + std::to_string(groups.size()) +
                      "\n重复文件数: " + std::to_string(duplicateCount) + "\n可释放空间: " +
                      formatSize(totalSize) + "\n";
  if (mediaCancelled) entry += "（扫描已被用户取消，结果不完整）\n";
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

  cache.prune(dirs);
  cache.save();

  result.set("groups", buildGroupsJson(groups));
  result.set("totalFiles", total);
  result.set("skipped", static_cast<int>(records.size() - valid.size()));
  result.set("hardlinkDups", hardlinkDups);
  result.set("cancelled", mediaCancelled);
  report(1.0, mediaCancelled
                  ? "已取消扫描（结果不完整）"
                  : "发现 " + std::to_string(groups.size()) + " 组重复" + typeText + "，共 " +
                        std::to_string(duplicateCount) + " 个重复文件");
  return result;
}

/* ------------------------------------------------------------------ 删除 */

namespace {
std::wstring volumeRootOf(const std::wstring& path) {
  wchar_t root[MAX_PATH] = {0};
  if (GetVolumePathNameW(path.c_str(), root, MAX_PATH)) return root;
  if (path.size() >= 3 && path[1] == L':') return path.substr(0, 3);
  return std::wstring();
}

// 注册表里该卷的回收站设置：NukeOnDelete=1 表示这个磁盘不使用回收站（删除即永久），
// MaxCapacity 是回收站容量上限（单位 MB）。没配置时退回 Windows 默认：卷容量的 5%
std::wstring volumeGuidKey(const std::wstring& volumeRoot) {
  wchar_t buffer[128] = {0};
  if (!GetVolumeNameForVolumeMountPointW(volumeRoot.c_str(), buffer, 128)) return std::wstring();
  std::wstring text = buffer;
  while (!text.empty() && text.back() == L'\\') text.pop_back();
  size_t pos = text.rfind(L"Volume{");
  if (pos == std::wstring::npos) return std::wstring();
  return text.substr(pos + 6);  // 从 '{' 开始：注册表键名是 Volume\{GUID}，不带 "Volume" 字样
}

bool readRecycleDword(const std::wstring& subKey, const wchar_t* name, DWORD* value) {
  DWORD data = 0;
  DWORD size = sizeof(data);
  DWORD type = 0;
  LONG result = RegGetValueW(HKEY_CURRENT_USER, subKey.c_str(), name, RRF_RT_REG_DWORD, &type,
                             &data, &size);
  if (result != ERROR_SUCCESS) return false;
  if (value) *value = data;
  return true;
}

struct RecycleSettings {
  bool nukeOnDelete = false;  // 该磁盘禁用回收站：删除直接永久
  double quotaBytes = 0;      // 该卷回收站容量上限（字节），0 表示未知
};

RecycleSettings queryRecycleSettings(const std::wstring& volumeRoot) {
  RecycleSettings settings;
  if (volumeRoot.empty()) return settings;
  const std::wstring base = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";

  DWORD value = 0;
  // 组策略：整个系统禁用回收站
  if (readRecycleDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer",
                       L"NoRecycleFiles", &value) && value != 0) {
    settings.nukeOnDelete = true;
  }
  // 全局设置
  if (readRecycleDword(base, L"NukeOnDelete", &value)) settings.nukeOnDelete = value != 0;

  // 单卷设置优先
  std::wstring guid = volumeGuidKey(volumeRoot);
  if (!guid.empty()) {
    std::wstring volumeKey = base + L"\\Volume\\" + guid;
    if (readRecycleDword(volumeKey, L"NukeOnDelete", &value)) settings.nukeOnDelete = value != 0;
    if (readRecycleDword(volumeKey, L"MaxCapacity", &value) && value > 0) {
      settings.quotaBytes = static_cast<double>(value) * 1024.0 * 1024.0;
    }
  }
  return settings;
}

// 回收站配额兜底估算：每卷默认是卷总容量的 5%（注册表没有配置 MaxCapacity 时用）
double recycleQuotaBytes(const std::wstring& volumeRoot) {
  ULARGE_INTEGER total{}, freeBytes{}, available{};
  if (volumeRoot.empty() ||
      !GetDiskFreeSpaceExW(volumeRoot.c_str(), &available, &total, &freeBytes)) {
    return 0;
  }
  return static_cast<double>(total.QuadPart) / 20.0;
}
}  // namespace

// 删除前预检：告诉界面哪些条目就算开着「删除到回收站」也进不了回收站（或被系统静默永久删除），
// 让用户在确认框里明确知情。只做估算与提示，真正的删除仍由 deletePaths 执行。
Json Engine::deletePlan(const std::vector<std::wstring>& paths, const std::wstring& kind) const {
  const bool recycle = config_->current().useRecycleBin;
  Json result = Json::object();
  result.set("ok", true);
  result.set("recycle", recycle);
  Json permanent = Json::array();  // 确定无法进回收站，将永久删除
  Json risky = Json::array();      // 很可能进不了回收站（非固定磁盘、超过回收站配额）
  double totalSize = 0;
  int count = 0;
  for (const auto& path : paths) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    uint64_t size = 0;
    if (GetFileAttributesExW(withLongPath(path).c_str(), GetFileExInfoStandard, &info)) {
      if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
      }
      ++count;
      totalSize += static_cast<double>(size);
    }
    if (!recycle) continue;

    auto pushRisk = [&path](Json& list, const char* reason, const std::string& text) {
      Json item = Json::object();
      item.set("path", qy::toUtf8(path));
      item.set("name", qy::toUtf8(qy::fileName(path)));
      item.set("reason", reason);
      item.set("text", text);
      list.push(item);
    };

    if (path.size() >= MAX_PATH - 12) {
      pushRisk(permanent, "long_path", "路径超过 248 字符，无法进回收站，将永久删除");
      continue;
    }
    std::wstring root = volumeRootOf(path);
    UINT type = root.empty() ? DRIVE_NO_ROOT_DIR : GetDriveTypeW(root.c_str());
    if (type != DRIVE_FIXED) {
      std::string kindText = type == DRIVE_REMOTE ? "网络驱动器" : "可移动磁盘或虚拟盘";
      pushRisk(risky, "non_fixed_drive",
               "位于" + kindText + "，如果没有启用回收站将被直接永久删除");
      continue;
    }
    // 查该卷真实配置：禁用回收站（NukeOnDelete）→ 必然直接永久删除；容量上限以注册表 MaxCapacity 为准，
    // 没配置时退回卷容量 5% 的默认估算
    RecycleSettings settings = queryRecycleSettings(root);
    if (settings.nukeOnDelete) {
      pushRisk(permanent, "nuke_on_delete", "所在磁盘已设置为不使用回收站，将直接永久删除");
      continue;
    }
    if (size > 0 && kind != L"folder") {
      double quota = settings.quotaBytes > 0 ? settings.quotaBytes : recycleQuotaBytes(root);
      if (quota > 0 && static_cast<double>(size) > quota) {
        pushRisk(risky, "oversize",
                 "体积 " + formatSize(static_cast<double>(size)) + " 超过回收站容量（约 " +
                     formatSize(quota) + "），会被直接永久删除");
      }
    }
  }
  result.set("count", count);
  result.set("totalSize", totalSize);
  result.set("permanent", permanent);
  result.set("risky", risky);
  return result;
}

Json Engine::deletePaths(const std::vector<std::wstring>& paths, const std::wstring& kind) {
  Json result = Json::object();
  Json deleted = Json::array();
  Json failed = Json::array();
  std::vector<std::wstring> deletedPaths;
  std::vector<std::wstring> failedPaths;
  std::vector<std::pair<std::wstring, std::string>> failedDetails;

  // 空文件夹要按“深的先删”：子目录删除后父目录才会变空，否则父目录删不掉
  std::vector<std::wstring> ordered = paths;
  std::sort(ordered.begin(), ordered.end(), [](const std::wstring& left, const std::wstring& right) {
    auto depth = [](const std::wstring& value) {
      return std::count(value.begin(), value.end(), L'\\');
    };
    return depth(left) > depth(right);
  });

  // 文件夹删除前逐个复核：扫描到删除之间目录里可能新进了文件；或者目录里本来就有枚举不到的
  // 内容（无权限子目录、junction、OneDrive 在线占位文件、SYSTEM 子目录）——
  // 回收站模式下 IFileOperation 会把整棵目录连内容一起移走，这类目录必须拒绝删除
  if (kind == L"folder") {
    std::vector<std::wstring> verified;
    for (const auto& path : ordered) {
      WIN32_FILE_ATTRIBUTE_DATA info{};
      if (GetFileAttributesExW(withLongPath(path).c_str(), GetFileExInfoStandard, &info) &&
          (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !folderProvablyEmpty(path)) {
        failedPaths.push_back(path);
        failedDetails.emplace_back(path, "文件夹不为空或含有无法确认的内容，已跳过");
        continue;
      }
      verified.push_back(path);
    }
    ordered.swap(verified);
  }

  bool recycle = config_->current().useRecycleBin;
  std::vector<std::wstring> permanentPaths;  // 回收站模式下因路径过长降级为永久删除的条目
  if (recycle && !ordered.empty()) {
    RecycleOutcome outcome = moveToRecycleBin(ordered);
    if (!outcome.available) {
      // 回收站调用失败时绝不偷偷改成永久删除，宁可整体报失败让用户知道
      for (const auto& path : ordered) {
        failedPaths.push_back(path);
        failedDetails.emplace_back(path, "无法调用回收站");
      }
    } else {
      std::vector<std::wstring> recycled;
      for (const auto& path : ordered) {
        bool overflow = std::find(outcome.overflow.begin(), outcome.overflow.end(), path) !=
                        outcome.overflow.end();
        if (overflow) {
          std::string message;
          if (deletePermanently(path, kind, &message)) {
            permanentPaths.push_back(path);
            deletedPaths.push_back(path);
            deleted.push(qy::toUtf8(path));
          } else if (pathStillExists(path)) {
            // 真删不掉才报失败；路径本来就不存在的话按“已删除”处理
            failedPaths.push_back(path);
            failedDetails.emplace_back(path, message);
          } else {
            deletedPaths.push_back(path);
            deleted.push(qy::toUtf8(path));
          }
        } else {
          recycled.push_back(path);
        }
      }
      for (const auto& path : recycled) {
        // IFileOperation 不逐项回报结果，用操作后的存在性判断
        if (!pathStillExists(path)) {
          deletedPaths.push_back(path);
          deleted.push(qy::toUtf8(path));
        } else {
          failedPaths.push_back(path);
          failedDetails.emplace_back(path, kind == L"folder" ? "文件夹不为空或正被占用"
                                                             : "删除失败（可能被占用）");
        }
      }
    }
  } else {
    for (const auto& path : ordered) {
      std::string message;
      if (deletePermanently(path, kind, &message)) {
        deletedPaths.push_back(path);
        deleted.push(qy::toUtf8(path));
      } else {
        failedPaths.push_back(path);
        failedDetails.emplace_back(path, message);
      }
    }
  }

  for (const auto& entry : failedDetails) {
    Json item = Json::object();
    item.set("path", qy::toUtf8(entry.first));
    item.set("message", entry.second);
    item.set("detail", entry.second);
    failed.push(item);
  }

  std::string entry = "\n" + std::string(60, '=') + "\n删除时间: " + localStamp() + "\n删除方式: " +
                      (recycle ? "移动到回收站" : "永久删除") + "\n" +
                      (kind == L"folder" ? "删除文件夹数: " : "删除文件数: ") +
                      std::to_string(deletedPaths.size()) + "\n";
  if (!permanentPaths.empty()) {
    entry += "其中 " + std::to_string(permanentPaths.size()) +
             " 个路径超过 248 字符，无法进回收站，已改为永久删除:\n";
    for (const auto& path : permanentPaths) {
      entry += "  - " + qy::toUtf8(path) + "\n";
    }
  }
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
    for (const auto& item : failedDetails) {
      entry += "  - ";
      entry += qy::toUtf8(kind == L"folder" ? item.first : qy::fileName(item.first));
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
  result.set("recycled", recycle);
  result.set("permanentFallback", static_cast<int>(permanentPaths.size()));
  return result;
}

}  // namespace dd
