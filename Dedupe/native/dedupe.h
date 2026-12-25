// 重复检测原生版：图片 / 视频 / 重复文件 / 空文件夹，界面走 WebView2。
#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "json.h"

namespace dd {

using qy::Json;

extern const wchar_t* const kAppName;
extern const wchar_t* const kWindowClass;
extern const wchar_t* const kPageHost;  // 页面虚拟主机：https://app.dedupe.local
extern const wchar_t* const kFileHost;  // 缩略图虚拟主机：https://file.dedupe.local

/* ------------------------------------------------------------------ 配置 */

struct Config {
  std::wstring lastDirectory;
  int imageThreshold = 5;  // 图片相似度阈值：允许的汉明距离位数 0-15
  int videoThreshold = 3;  // 视频相似度阈值：平均每帧允许的距离位数 0-10
  bool useRecycleBin = true;  // 删除是否走回收站（关掉才是永久删除）
  bool recursive = true;      // 递归扫描子目录
  int minFileSize = 0;        // 忽略小于该字节数的文件，0 = 不过滤
  int batchSize = 50;         // 分批显示条数
  std::wstring geometry;      // 窗口位置尺寸 "1140x774+358+131"
  std::vector<std::wstring> imageExtensions;  // 带点、小写
  std::vector<std::wstring> videoExtensions;
};

class ConfigStore {
 public:
  explicit ConfigStore(std::wstring appRoot);

  void load();
  Json snapshot() const;
  void applyPatch(const Json& patch);  // 页面传来的字段：lastDirectory / threshold / recursive
  void setGeometry(const std::wstring& geometry);
  Config current() const;

  std::wstring filePath() const;

 private:
  void save(const Config& config);

  mutable std::mutex mutex_;
  std::wstring appRoot_;
  Config config_;
};

/* ------------------------------------------------------------------ 扫描 */

struct ScanProgress {
  double value = 0;         // 0-1
  std::string message;      // 状态文案
};

class Engine {
 public:
  Engine(std::wstring appRoot, ConfigStore* config);

  // args: { mode: "image"|"video"|"file"|"empty_folder", dirs: [..], recursive,
  //         threshold: 图片阈值, videoThreshold: 视频阈值 }
  Json scan(const Json& args, const std::function<void(const ScanProgress&)>& progress,
            std::atomic<bool>* cancel);

  // 删除前预检：统计哪些条目在回收站模式下也进不了回收站（路径过长、非固定磁盘、超过配额）
  Json deletePlan(const std::vector<std::wstring>& paths, const std::wstring& kind) const;

  // paths + kind("file"|"folder")，逐个删除并写日志
  Json deletePaths(const std::vector<std::wstring>& paths, const std::wstring& kind);
  Json fileInfo(const std::wstring& path);

  Json logRead() const;
  Json logClear();
  Json logSave(const std::wstring& target) const;
  std::wstring logPath() const;

 private:
  void appendLogEntry(const std::string& entry) const;

  std::wstring appRoot_;
  ConfigStore* config_;
  mutable std::mutex logMutex_;
};

// 文件大小格式化，与旧版 utils.format_file_size 一致
std::string formatSize(double bytes);

}  // namespace dd
