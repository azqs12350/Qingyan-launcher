#include "util.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace qy {

namespace {

// 调用 WIC 的线程未必初始化过 COM：按需初始化，已初始化（含 MTA）时直接沿用
class ComScope {
 public:
  ComScope() { owned_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)); }
  ~ComScope() {
    if (owned_) CoUninitialize();
  }
  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;

 private:
  bool owned_ = false;
};

ComPtr<IWICImagingFactory> createWicFactory() {
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) return nullptr;
  return factory;
}

bool encodePngWic(IWICImagingFactory* factory, IWICBitmapSource* source, UINT width, UINT height,
                  const std::wstring& outPath) {
  if (!factory || !source || width == 0 || height == 0) return false;
  ensureDir(parentDir(outPath));

  // 先写 .tmp 再替换：中途失败也不会把已有的 icon.png 截成 0 字节
  std::wstring tempPath = outPath + L".tmp";
  ComPtr<IWICStream> stream;
  if (FAILED(factory->CreateStream(stream.GetAddressOf()))) return false;
  if (FAILED(stream->InitializeFromFilename(tempPath.c_str(), GENERIC_WRITE))) return false;

  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf()))) {
    return false;
  }
  if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;

  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> properties;
  if (FAILED(encoder->CreateNewFrame(frame.GetAddressOf(), properties.GetAddressOf()))) return false;
  if (FAILED(frame->Initialize(properties.Get()))) return false;
  if (FAILED(frame->SetSize(width, height))) return false;

  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&format))) return false;
  if (FAILED(frame->WriteSource(source, nullptr))) return false;
  if (FAILED(frame->Commit())) return false;
  bool committed = SUCCEEDED(encoder->Commit());

  stream.Reset();  // 释放文件句柄后才能替换目标文件
  encoder.Reset();
  frame.Reset();

  if (!committed) {
    DeleteFileW(tempPath.c_str());
    return false;
  }
  if (!MoveFileExW(tempPath.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tempPath.c_str());
    return false;
  }
  return true;
}

std::wstring errorText(DWORD code) {
  wchar_t* buffer = nullptr;
  DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                    FORMAT_MESSAGE_IGNORE_INSERTS,
                                nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
  std::wstring text;
  if (length && buffer) {
    text.assign(buffer, length);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
      text.pop_back();
    }
  }
  LocalFree(buffer);
  return text;
}

}  // namespace

std::wstring toWide(const std::string& utf8) {
  if (utf8.empty()) return std::wstring();
  int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) return std::wstring();
  std::wstring out(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), length);
  return out;
}

std::string toUtf8(const std::wstring& wide) {
  if (wide.empty()) return std::string();
  int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
                                   nullptr, nullptr);
  if (length <= 0) return std::string();
  std::string out(static_cast<size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), length,
                      nullptr, nullptr);
  return out;
}

bool pathExists(const std::wstring& path) {
  if (path.empty()) return false;
  return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool dirExists(const std::wstring& path) {
  DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool fileExists(const std::wstring& path) {
  DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool ensureDir(const std::wstring& path) {
  if (path.empty()) return false;
  std::error_code code;
  fs::create_directories(fs::path(path), code);
  return dirExists(path);
}

bool removeTree(const std::wstring& path) {
  std::error_code code;
  fs::remove_all(fs::path(path), code);
  return !code;
}

bool copyFileTo(const std::wstring& from, const std::wstring& to) {
  std::error_code code;
  fs::copy_file(fs::path(from), fs::path(to), fs::copy_options::overwrite_existing, code);
  return !code;
}

std::string readTextFile(const std::wstring& path) {
  std::ifstream stream(fs::path(path), std::ios::binary);
  if (!stream) return std::string();
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return buffer.str();
}

bool writeTextFile(const std::wstring& path, const std::string& content) {
  std::error_code code;
  fs::path parent = fs::path(path).parent_path();
  if (!parent.empty()) fs::create_directories(parent, code);

  std::wstring temp = path + L".tmp";
  {
    std::ofstream stream(fs::path(temp), std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    // 写完先 flush 并确认流状态，再原子替换目标；失败时目标文件保持原样
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.flush();
    if (!stream) return false;
  }
  // MoveFileExW 的 REPLACE_EXISTING 在同一卷上是原子替换，不会出现「先删目标再改名」的空窗
  if (MoveFileExW(temp.c_str(), path.c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE) {
    return true;
  }
  DeleteFileW(temp.c_str());
  return false;
}

std::vector<std::wstring> listSubDirectories(const std::wstring& dir) {
  std::vector<std::wstring> out;
  std::error_code code;
  fs::directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, code);
  if (code) return out;
  for (const auto& entry : it) {
    std::error_code entryCode;
    if (entry.is_directory(entryCode)) out.push_back(entry.path().wstring());
  }
  return out;
}

std::vector<std::wstring> listFiles(const std::wstring& dir) {
  std::vector<std::wstring> out;
  std::error_code code;
  fs::directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, code);
  if (code) return out;
  for (const auto& entry : it) {
    std::error_code entryCode;
    if (entry.is_regular_file(entryCode)) out.push_back(entry.path().wstring());
  }
  return out;
}

size_t fileSize(const std::wstring& path) {
  std::error_code code;
  auto size = fs::file_size(fs::path(path), code);
  return code ? 0 : static_cast<size_t>(size);
}

std::wstring fileName(const std::wstring& path) {
  return fs::path(path).filename().wstring();
}

std::wstring fileStem(const std::wstring& path) {
  return fs::path(path).stem().wstring();
}

std::wstring fileExtension(const std::wstring& path) {
  std::wstring ext = fs::path(path).extension().wstring();
  if (ext.empty()) return ext;
  if (ext.front() == L'.') ext.erase(ext.begin());
  for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
  return ext;
}

std::wstring parentDir(const std::wstring& path) {
  std::wstring parent = fs::path(path).parent_path().wstring();
  return parent.empty() ? path : parent;
}

std::wstring joinPath(const std::wstring& a, const std::wstring& b) {
  if (a.empty()) return b;
  fs::path base(a);
  base /= fs::path(b);
  return base.wstring();
}

std::wstring absolutePath(const std::wstring& path) {
  std::error_code code;
  auto absolute = fs::absolute(fs::path(path), code);
  if (code) return path;
  return fs::weakly_canonical(absolute, code).wstring();
}

std::wstring exeDir() {
  static std::wstring cached;
  if (!cached.empty()) return cached;
  wchar_t buffer[MAX_PATH * 2];
  DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
  cached = parentDir(std::wstring(buffer, length));
  return cached;
}

std::wstring appDataDir() {
  wchar_t* roaming = nullptr;
  std::wstring base;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)) && roaming) {
    base = roaming;
  } else {
    base = L"C:\\Users\\Public\\AppData\\Roaming";
  }
  CoTaskMemFree(roaming);
  return base;
}

std::string nowIso() {
  SYSTEMTIME utc;
  GetSystemTime(&utc);
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", utc.wYear, utc.wMonth,
                utc.wDay, utc.wHour, utc.wMinute, utc.wSecond, utc.wMilliseconds);
  return buffer;
}

std::string randomId() {
  static std::mt19937_64 engine{std::random_device{}()};
  uint64_t value = engine();
  char buffer[12];
  std::snprintf(buffer, sizeof(buffer), "%04x%04x", static_cast<unsigned>(value & 0xFFFF),
                static_cast<unsigned>((value >> 16) & 0xFFFF));
  return buffer;
}

void appendLog(const std::wstring& dir, const std::string& name, const std::string& message) {
  ensureDir(dir);
  std::wstring file = joinPath(dir, toWide(name) + L".log");
  // 单文件超过 1 MB 就滚动成 .log.1（只保留一个历史文件），避免日志无限增长
  const size_t kMaxBytes = 1024 * 1024;
  if (fileSize(file) > kMaxBytes) {
    std::wstring backup = file + L".1";
    std::error_code code;
    fs::remove(fs::path(backup), code);
    fs::rename(fs::path(file), fs::path(backup), code);
  }
  std::ofstream stream(fs::path(file), std::ios::binary | std::ios::app);
  if (!stream) return;
  stream << "[" << nowIso() << "] " << message << "\n";
}

void appendLogF(const std::wstring& dir, const std::string& name, const char* format, ...) {
  char buffer[2048];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  appendLog(dir, name, buffer);
}

std::string base64Encode(const std::vector<unsigned char>& bytes) {
  static const char* table =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(bytes.size() * 4 / 3 + 4);
  size_t i = 0;
  for (; i + 2 < bytes.size(); i += 3) {
    unsigned value = (bytes[i] << 16) | (bytes[i + 1] << 8) | bytes[i + 2];
    out.push_back(table[(value >> 18) & 0x3F]);
    out.push_back(table[(value >> 12) & 0x3F]);
    out.push_back(table[(value >> 6) & 0x3F]);
    out.push_back(table[value & 0x3F]);
  }
  if (i < bytes.size()) {
    unsigned value = bytes[i] << 16;
    bool hasSecond = i + 1 < bytes.size();
    if (hasSecond) value |= bytes[i + 1] << 8;
    out.push_back(table[(value >> 18) & 0x3F]);
    out.push_back(table[(value >> 12) & 0x3F]);
    out.push_back(hasSecond ? table[(value >> 6) & 0x3F] : '=');
    out.push_back('=');
  }
  return out;
}

bool readFileBytes(const std::wstring& path, std::vector<unsigned char>* out) {
  std::ifstream stream(fs::path(path), std::ios::binary);
  if (!stream) return false;
  stream.seekg(0, std::ios::end);
  std::streamoff size = stream.tellg();
  if (size < 0) return false;
  stream.seekg(0, std::ios::beg);
  out->resize(static_cast<size_t>(size));
  if (size > 0) stream.read(reinterpret_cast<char*>(out->data()), size);
  return static_cast<bool>(stream) || stream.gcount() == size;
}

bool scaleImageToPng(const std::wstring& source, const std::wstring& outPath, int size) {
  if (size <= 0 || !fileExists(source)) return false;

  ComScope com;
  auto factory = createWicFactory();
  if (!factory) return false;

  ComPtr<IWICBitmapDecoder> decoder;
  HRESULT hr = factory->CreateDecoderFromFilename(source.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand,
                                                  decoder.GetAddressOf());
  if (FAILED(hr)) return false;

  ComPtr<IWICBitmapFrameDecode> frame;
  // ICO 是多帧的（16/32/48/256 各一张），得挑最大的那帧，否则会被缩到 16px 糊成一片
  UINT frameCount = 0;
  if (SUCCEEDED(decoder->GetFrameCount(&frameCount)) && frameCount > 1) {
    UINT bestArea = 0;
    for (UINT i = 0; i < frameCount; ++i) {
      ComPtr<IWICBitmapFrameDecode> candidate;
      UINT candidateWidth = 0;
      UINT candidateHeight = 0;
      if (FAILED(decoder->GetFrame(i, candidate.GetAddressOf()))) continue;
      if (FAILED(candidate->GetSize(&candidateWidth, &candidateHeight))) continue;
      UINT area = candidateWidth * candidateHeight;
      if (area > bestArea) {
        bestArea = area;
        frame = candidate;
      }
    }
    if (!frame) {
      if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) return false;
    }
  } else if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) {
    return false;
  }

  UINT width = 0;
  UINT height = 0;
  if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0) return false;

  // 等比缩到 size 见方；本身已够小的图不放大，避免糊掉
  UINT longest = width > height ? width : height;
  UINT target = static_cast<UINT>(size);
  UINT outWidth = width;
  UINT outHeight = height;
  if (longest > target) {
    outWidth = static_cast<UINT>((static_cast<unsigned long long>(width) * target + longest - 1) /
                                 longest);
    outHeight = static_cast<UINT>((static_cast<unsigned long long>(height) * target + longest - 1) /
                                  longest);
    if (outWidth == 0) outWidth = 1;
    if (outHeight == 0) outHeight = 1;
  }

  ComPtr<IWICBitmapScaler> scaler;
  if (FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf()))) return false;
  hr = scaler->Initialize(frame.Get(), outWidth, outHeight, WICBitmapInterpolationModeFant);
  if (FAILED(hr)) return false;

  return encodePngWic(factory.Get(), scaler.Get(), outWidth, outHeight, outPath);
}

bool writePngFromHicon(HICON icon, const std::wstring& outPath, int maxSize) {
  if (!icon) return false;

  ComScope com;
  auto factory = createWicFactory();
  if (!factory) return false;

  // 注意：不能用「CreateDIBSection + DrawIconEx」取像素。
  // 老式图标（只有颜色位图 + AND 掩码、没有 32bpp alpha）画到 32 位 DIB 上时
  // GDI 不会补 alpha，取出来整张 alpha=0，页面就显示成空白方块。
  // WIC 的 CreateBitmapFromHICON 会正确合成掩码并生成 alpha，两类图标都能用。
  ComPtr<IWICBitmap> bitmap;
  if (FAILED(factory->CreateBitmapFromHICON(icon, bitmap.GetAddressOf()))) return false;

  UINT width = 0;
  UINT height = 0;
  if (FAILED(bitmap->GetSize(&width, &height)) || width == 0 || height == 0) return false;

  UINT longest = width > height ? width : height;
  UINT target = static_cast<UINT>(maxSize);
  if (longest <= target) {
    return encodePngWic(factory.Get(), bitmap.Get(), width, height, outPath);
  }

  // 只缩不放：32px 的老图标放大只会糊，保持原尺寸让浏览器自己缩
  UINT outWidth =
      static_cast<UINT>((static_cast<unsigned long long>(width) * target + longest - 1) / longest);
  UINT outHeight =
      static_cast<UINT>((static_cast<unsigned long long>(height) * target + longest - 1) / longest);
  if (outWidth == 0) outWidth = 1;
  if (outHeight == 0) outHeight = 1;

  ComPtr<IWICBitmapScaler> scaler;
  if (FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf()))) return false;
  if (FAILED(scaler->Initialize(bitmap.Get(), outWidth, outHeight, WICBitmapInterpolationModeFant))) {
    return false;
  }
  return encodePngWic(factory.Get(), scaler.Get(), outWidth, outHeight, outPath);
}

bool extractIconPng(const std::wstring& source, const std::wstring& outPath, int size) {
  // 图片文件（png/jpg/ico/bmp）直接解码缩放，别去走 shell 图标
  std::wstring extension = fileExtension(source);
  for (auto& ch : extension) ch = static_cast<wchar_t>(towlower(ch));
  if (extension == L"png" || extension == L"jpg" || extension == L"jpeg" || extension == L"ico" ||
      extension == L"bmp") {
    if (scaleImageToPng(source, outPath, size)) return true;
  }

  HICON icon = nullptr;
  HICON candidates[4] = {nullptr, nullptr, nullptr, nullptr};
  int sizes[4] = {256, 128, 64, 32};
  for (int i = 0; i < 4; ++i) {
    HICON found = nullptr;
    UINT count = PrivateExtractIconsW(source.c_str(), 0, sizes[i], sizes[i], &found, nullptr, 1, 0);
    if (count > 0 && found) {
      candidates[i] = found;
      if (!icon) icon = found;
    }
  }
  if (!icon) {
    // 快捷方式、目录或特殊文件：交给 shell 拿关联图标
    SHFILEINFOW info{};
    if (SHGetFileInfoW(source.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON)) {
      icon = info.hIcon;
    }
  }
  if (!icon) return false;

  bool ok = writePngFromHicon(icon, outPath, size);

  if (icon) DestroyIcon(icon);
  for (HICON candidate : candidates) {
    if (candidate && candidate != icon) DestroyIcon(candidate);
  }
  return ok;
}

namespace {

// 取解码器里面积最大的一帧（ICO 内是 16/32/48/256 多帧）
ComPtr<IWICBitmapFrameDecode> decodeLargestFrame(IWICImagingFactory* factory,
                                                 const std::wstring& source) {
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromFilename(source.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand,
                                                decoder.GetAddressOf()))) {
    return nullptr;
  }
  UINT frameCount = 0;
  if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) return nullptr;

  ComPtr<IWICBitmapFrameDecode> best;
  UINT bestArea = 0;
  for (UINT i = 0; i < frameCount; ++i) {
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width = 0;
    UINT height = 0;
    if (FAILED(decoder->GetFrame(i, frame.GetAddressOf()))) continue;
    if (FAILED(frame->GetSize(&width, &height))) continue;
    UINT area = width * height;
    if (area > bestArea) {
      bestArea = area;
      best = frame;
    }
  }
  return best;
}

// 生成一帧 ICO 内嵌位图：BITMAPINFOHEADER + 倒序 32bpp BGRA + 全零 AND 掩码（alpha 已表达透明）
bool buildIcoDibEntry(IWICImagingFactory* factory, IWICBitmapSource* source, UINT size,
                      std::vector<unsigned char>* out) {
  if (!out || size == 0) return false;

  ComPtr<IWICBitmapScaler> scaler;
  if (FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf()))) return false;
  if (FAILED(scaler->Initialize(source, size, size, WICBitmapInterpolationModeFant))) return false;

  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf()))) return false;
  if (FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return false;
  }

  UINT stride = size * 4;
  std::vector<unsigned char> pixels(static_cast<size_t>(stride) * size);
  if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()),
                                   pixels.data()))) {
    return false;
  }

  UINT maskStride = ((size + 31) / 32) * 4;
  std::vector<unsigned char> mask(static_cast<size_t>(maskStride) * size, 0);

  BITMAPINFOHEADER header{};
  header.biSize = sizeof(BITMAPINFOHEADER);
  header.biWidth = static_cast<LONG>(size);
  header.biHeight = static_cast<LONG>(size * 2);  // XOR + AND 高度翻倍
  header.biPlanes = 1;
  header.biBitCount = 32;
  header.biCompression = BI_RGB;
  header.biSizeImage = stride * size;

  out->assign(sizeof(BITMAPINFOHEADER) + pixels.size() + mask.size(), 0);
  std::memcpy(out->data(), &header, sizeof(header));
  unsigned char* cursor = out->data() + sizeof(header);
  for (UINT row = 0; row < size; ++row) {
    // DIB 是自下而上存储
    const unsigned char* srcRow = pixels.data() + static_cast<size_t>(size - 1 - row) * stride;
    std::memcpy(cursor, srcRow, stride);
    cursor += stride;
  }
  std::memcpy(cursor, mask.data(), mask.size());
  return true;
}

}  // namespace

bool writeIcoFromImage(const std::wstring& source, const std::wstring& outPath) {
  if (!fileExists(source) || outPath.empty()) return false;

  ComScope com;
  auto factory = createWicFactory();
  if (!factory) return false;

  auto frame = decodeLargestFrame(factory.Get(), source);
  if (!frame) return false;

  const UINT sizes[] = {16, 24, 32, 48, 64, 128, 256};
  struct Entry {
    UINT size = 0;
    std::vector<unsigned char> bytes;
  };
  std::vector<Entry> entries;
  entries.reserve(ARRAYSIZE(sizes));
  for (UINT size : sizes) {
    Entry entry;
    entry.size = size;
    if (!buildIcoDibEntry(factory.Get(), frame.Get(), size, &entry.bytes)) return false;
    entries.push_back(std::move(entry));
  }

  std::vector<unsigned char> file;
  UINT headerBytes = 6 + 16 * static_cast<UINT>(entries.size());
  file.reserve(headerBytes + 256 * 256 * 5);

  auto put16 = [&file](unsigned value) {
    file.push_back(static_cast<unsigned char>(value & 0xFF));
    file.push_back(static_cast<unsigned char>((value >> 8) & 0xFF));
  };
  auto put32 = [&file](unsigned value) {
    file.push_back(static_cast<unsigned char>(value & 0xFF));
    file.push_back(static_cast<unsigned char>((value >> 8) & 0xFF));
    file.push_back(static_cast<unsigned char>((value >> 16) & 0xFF));
    file.push_back(static_cast<unsigned char>((value >> 24) & 0xFF));
  };

  put16(0);  // reserved
  put16(1);  // type: icon
  put16(static_cast<unsigned>(entries.size()));

  UINT offset = headerBytes;
  for (const Entry& entry : entries) {
    unsigned char dimension = static_cast<unsigned char>(entry.size >= 256 ? 0 : entry.size);
    file.push_back(dimension);
    file.push_back(dimension);
    file.push_back(0);  // color count
    file.push_back(0);  // reserved
    put16(1);           // planes
    put16(32);          // bit count
    put32(static_cast<unsigned>(entry.bytes.size()));
    put32(offset);
    offset += static_cast<UINT>(entry.bytes.size());
  }
  for (const Entry& entry : entries) {
    file.insert(file.end(), entry.bytes.begin(), entry.bytes.end());
  }

  ensureDir(parentDir(outPath));
  std::wstring tempPath = outPath + L".tmp";
  {
    std::ofstream stream(tempPath.c_str(), std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    stream.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    stream.close();
    if (!stream) {
      DeleteFileW(tempPath.c_str());
      return false;
    }
  }
  if (!MoveFileExW(tempPath.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tempPath.c_str());
    return false;
  }
  return true;
}

namespace {

const wchar_t* const kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// 值名按 exe 名区分，避免和别的工具的 "QingYan" 撞车
const wchar_t* const kAutoStartValue = L"QingYanLauncher";

}  // namespace

bool setAutoStart(bool enabled, const std::wstring& command, std::wstring* error) {
  HKEY key = nullptr;
  LONG status = RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                                nullptr);
  if (status != ERROR_SUCCESS) {
    if (error) *error = errorText(static_cast<DWORD>(status));
    return false;
  }

  bool ok = true;
  if (enabled) {
    // REG_SZ 必须带上结尾的 L'\0'，否则部分系统会把最后一位吃掉
    DWORD bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    status = RegSetValueExW(key, kAutoStartValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(command.c_str()), bytes);
    if (status != ERROR_SUCCESS) {
      ok = false;
      if (error) *error = errorText(static_cast<DWORD>(status));
    }
  } else {
    status = RegDeleteValueW(key, kAutoStartValue);
    // 本来就不存在也算成功
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) {
      ok = false;
      if (error) *error = errorText(static_cast<DWORD>(status));
    }
  }
  RegCloseKey(key);
  return ok;
}

bool isAutoStartEnabled() {
  HKEY key = nullptr;
  LONG status = RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key);
  if (status != ERROR_SUCCESS) return false;

  DWORD type = 0;
  DWORD bytes = 0;
  status = RegQueryValueExW(key, kAutoStartValue, nullptr, &type, nullptr, &bytes);
  bool exists = status == ERROR_SUCCESS && type == REG_SZ && bytes > sizeof(wchar_t);
  RegCloseKey(key);
  return exists;
}

bool shellOpen(const std::wstring& target, std::wstring* error) {
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
  info.lpVerb = L"open";
  info.lpFile = target.c_str();
  info.lpDirectory = parentDir(target).c_str();
  info.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&info)) {
    if (error) *error = errorText(GetLastError());
    return false;
  }
  if (info.hProcess) CloseHandle(info.hProcess);
  return true;
}

bool shellOpenUrl(const std::wstring& url, std::wstring* error) {
  return shellOpen(url, error);
}

bool shellReveal(const std::wstring& path) {
  std::wstring command = L"/select,\"" + path + L"\"";
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.lpVerb = L"open";
  info.lpFile = L"explorer.exe";
  info.lpParameters = command.c_str();
  info.nShow = SW_SHOWNORMAL;
  return ShellExecuteExW(&info) != 0;
}

HANDLE spawnProcess(const std::wstring& exe, const std::wstring& arguments, const std::wstring& cwd,
                    bool hidden, HANDLE stdioWrite) {
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESHOWWINDOW;
  startup.wShowWindow = hidden ? SW_HIDE : SW_SHOWNORMAL;
  if (stdioWrite) {
    startup.dwFlags |= STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = stdioWrite;
    startup.hStdError = stdioWrite;
  }
  PROCESS_INFORMATION process{};

  std::wstring commandLine = L"\"" + exe + L"\"";
  if (!arguments.empty()) commandLine += L" " + arguments;
  std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
  mutableCommand.push_back(L'\0');

  DWORD flags = CREATE_UNICODE_ENVIRONMENT;
  if (hidden) flags |= CREATE_NO_WINDOW;

  BOOL ok = CreateProcessW(exe.c_str(), mutableCommand.data(), nullptr, nullptr,
                           stdioWrite ? TRUE : FALSE, flags, nullptr,
                           cwd.empty() ? nullptr : cwd.c_str(), &startup, &process);
  if (!ok) return nullptr;
  CloseHandle(process.hThread);
  return process.hProcess;
}

bool waitExit(HANDLE process, DWORD timeoutMs, DWORD* exitCode) {
  if (!process) return false;
  DWORD wait = WaitForSingleObject(process, timeoutMs);
  if (wait != WAIT_OBJECT_0) return false;
  DWORD code = 0;
  GetExitCodeProcess(process, &code);
  if (exitCode) *exitCode = code;
  return true;
}

}  // namespace qy
