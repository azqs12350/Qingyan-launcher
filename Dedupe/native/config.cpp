#include "dedupe.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "util.h"

namespace dd {

namespace {

const char* const kDefaultImageExtensions[] = {
    ".jpg", ".jpeg", ".jpe", ".jfif", ".pjpeg", ".pjp", ".png", ".apng", ".bmp", ".dib", ".gif",
    ".webp", ".tiff", ".tif", ".ico", ".icon", ".svg", ".ai", ".eps", ".heic", ".heif", ".hif",
    ".raw", ".cr2", ".nef", ".orf", ".sr2", ".arw", ".dng", ".rw2", ".raf", ".psd", ".psb",
    ".tga", ".pcx", ".ppm", ".pgm", ".pbm", ".exr", ".hdr"};

const char* const kDefaultVideoExtensions[] = {
    ".mp4", ".mpv", ".m4v", ".avi", ".mov", ".qt", ".mkv", ".mk3d", ".webm", ".flv", ".f4v",
    ".wmv", ".asf", ".3gp", ".3g2", ".mpg", ".mpeg", ".mpe", ".m2t", ".m2ts", ".mts", ".ts",
    ".rm", ".rmvb", ".vob", ".divx", ".ogv", ".dat"};

std::wstring normalizeExtension(const std::string& raw) {
  std::string lower = raw;
  for (auto& c : lower) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
  if (lower.empty()) return std::wstring();
  if (lower[0] != '.') lower.insert(lower.begin(), '.');
  return qy::toWide(lower);
}

std::vector<std::wstring> readExtensionList(const Json& root, const char* key,
                                            const char* const* defaults, size_t count) {
  std::vector<std::wstring> result;
  const Json* fileTypes = root.find("file_types");
  const Json* list = fileTypes ? fileTypes->find(key) : nullptr;
  if (list && list->isArray()) {
    for (const Json& item : list->items()) {
      std::wstring ext = normalizeExtension(item.str());
      if (!ext.empty()) result.push_back(ext);
    }
  }
  if (result.empty()) {
    for (size_t i = 0; i < count; ++i) result.push_back(qy::toWide(defaults[i]));
  }
  // 保持原有顺序（默认表按常用度排的），只做去重；排序会把 jpg/png 挤到列表后面，
  // 界面「支持格式」只显示前 10 个，就会变成 AI/APNG/ARW 这种没人看的组合
  std::vector<std::wstring> ordered;
  for (const auto& ext : result) {
    if (std::find(ordered.begin(), ordered.end(), ext) == ordered.end()) ordered.push_back(ext);
  }
  result.swap(ordered);
  return result;
}

Json stringArray(const std::vector<std::wstring>& values) {
  Json array = Json::array();
  for (const auto& value : values) array.push(qy::toUtf8(value));
  return array;
}

}  // namespace

ConfigStore::ConfigStore(std::wstring appRoot) : appRoot_(std::move(appRoot)) {}

std::wstring ConfigStore::filePath() const { return qy::joinPath(appRoot_, L"config.json"); }

void ConfigStore::load() {
  std::lock_guard<std::mutex> lock(mutex_);
  Config config;
  config.imageExtensions =
      readExtensionList(Json(), "image_extensions", kDefaultImageExtensions,
                        sizeof(kDefaultImageExtensions) / sizeof(kDefaultImageExtensions[0]));
  config.videoExtensions =
      readExtensionList(Json(), "video_extensions", kDefaultVideoExtensions,
                        sizeof(kDefaultVideoExtensions) / sizeof(kDefaultVideoExtensions[0]));

  std::string text = qy::readTextFile(filePath());
  bool ok = false;
  Json root = text.empty() ? Json() : Json::parse(text, &ok);
  if (ok && root.isObject()) {
    config.lastDirectory = qy::toWide(root.strAt("last_directory"));
    double threshold = root.numAt("similarity_threshold", 5);
    if (threshold >= 0 && threshold <= 10) config.threshold = static_cast<int>(std::lround(threshold));
    config.recursive = root.boolAt("recursive", true);
    double batch = root.numAt("display_batch_size", 50);
    if (batch >= 10 && batch <= 500) config.batchSize = static_cast<int>(batch);
    config.geometry = qy::toWide(root.strAt("window_geometry"));

    config.imageExtensions = readExtensionList(root, "image_extensions", kDefaultImageExtensions,
                                               sizeof(kDefaultImageExtensions) /
                                                   sizeof(kDefaultImageExtensions[0]));
    config.videoExtensions = readExtensionList(root, "video_extensions", kDefaultVideoExtensions,
                                               sizeof(kDefaultVideoExtensions) /
                                                   sizeof(kDefaultVideoExtensions[0]));
  }
  config_ = config;
}

Config ConfigStore::current() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_;
}

Json ConfigStore::snapshot() const {
  Config config = current();
  Json root = Json::object();
  root.set("lastDirectory", qy::toUtf8(config.lastDirectory));
  root.set("threshold", config.threshold);
  root.set("recursive", config.recursive);
  root.set("batchSize", config.batchSize);
  root.set("geometry", qy::toUtf8(config.geometry));
  root.set("imageExtensions", stringArray(config.imageExtensions));
  root.set("videoExtensions", stringArray(config.videoExtensions));

  // 与旧版界面的「支持格式」文案保持一致：前 10 个 + ...
  auto joinFormats = [](const std::vector<std::wstring>& list) -> std::string {
    if (list.empty()) return std::string();
    std::string text;
    size_t shown = 0;
    for (const auto& ext : list) {
      if (shown >= 10) break;
      if (!text.empty()) text += "/";
      std::wstring upper = ext;
      if (!upper.empty() && upper[0] == L'.') upper.erase(upper.begin());
      for (auto& c : upper) c = static_cast<wchar_t>(towupper(c));
      text += qy::toUtf8(upper);
      ++shown;
    }
    if (list.size() > 10) text += "...";
    return text;
  };
  std::string imageText = joinFormats(config.imageExtensions);
  std::string videoText = joinFormats(config.videoExtensions);
  root.set("formatsText", "支持格式:图片(" + imageText + ") | 视频(" + videoText + ")");
  return root;
}

void ConfigStore::applyPatch(const Json& patch) {
  Config config = current();
  if (patch.has("lastDirectory")) config.lastDirectory = qy::toWide(patch.strAt("lastDirectory"));
  if (patch.has("threshold")) {
    double threshold = patch.numAt("threshold", config.threshold);
    config.threshold = static_cast<int>(std::lround(std::max(0.0, std::min(10.0, threshold))));
  }
  if (patch.has("recursive")) config.recursive = patch.boolAt("recursive", config.recursive);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
  }
  save(config);
}

void ConfigStore::setGeometry(const std::wstring& geometry) {
  Config config = current();
  if (config.geometry == geometry) return;
  config.geometry = geometry;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.geometry = geometry;
  }
  save(config);
}

void ConfigStore::save(const Config& config) {
  Json root = Json::object();
  root.set("last_directory", qy::toUtf8(config.lastDirectory));
  root.set("theme", "dark");
  root.set("display_batch_size", config.batchSize);
  root.set("window_geometry", qy::toUtf8(config.geometry));
  root.set("similarity_threshold", config.threshold);
  root.set("recursive", config.recursive);

  Json fileTypes = Json::object();
  fileTypes.set("image_extensions", stringArray(config.imageExtensions));
  fileTypes.set("video_extensions", stringArray(config.videoExtensions));
  root.set("file_types", fileTypes);

  qy::ensureDir(appRoot_);
  // 先写临时文件再原子替换，避免写一半被中断留下残缺 config.json
  std::wstring target = filePath();
  std::wstring temp = target + L".tmp";
  if (!qy::writeTextFile(temp, root.dump(2))) return;
  if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(temp.c_str());
  }
}

}  // namespace dd
