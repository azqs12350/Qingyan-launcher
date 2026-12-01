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

namespace fs = std::filesystem;

namespace qy {

namespace {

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

uint32_t crcTable[256];
bool crcReady = false;

void initCrc() {
  if (crcReady) return;
  for (uint32_t n = 0; n < 256; ++n) {
    uint32_t c = n;
    for (int k = 0; k < 8; ++k) {
      c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    }
    crcTable[n] = c;
  }
  crcReady = true;
}

uint32_t crc32(const unsigned char* data, size_t length) {
  initCrc();
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < length; ++i) {
    c = crcTable[(c ^ data[i]) & 0xFF] ^ (c >> 8);
  }
  return c ^ 0xFFFFFFFFu;
}

void pushBe32(std::vector<unsigned char>& out, uint32_t v) {
  out.push_back(static_cast<unsigned char>((v >> 24) & 0xFF));
  out.push_back(static_cast<unsigned char>((v >> 16) & 0xFF));
  out.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
  out.push_back(static_cast<unsigned char>(v & 0xFF));
}

void pushChunk(std::vector<unsigned char>& png, const char type[4],
               const std::vector<unsigned char>& data) {
  pushBe32(png, static_cast<uint32_t>(data.size()));
  size_t crcStart = png.size();
  png.insert(png.end(), type, type + 4);
  png.insert(png.end(), data.begin(), data.end());
  uint32_t crc = crc32(png.data() + crcStart, png.size() - crcStart);
  pushBe32(png, crc);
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
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!stream) return false;
  }
  fs::rename(fs::path(temp), fs::path(path), code);
  if (code) {
    std::error_code removeCode;
    fs::remove(fs::path(path), removeCode);
    code.clear();
    fs::rename(fs::path(temp), fs::path(path), code);
  }
  return !code;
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

std::vector<std::wstring> listFilesRecursive(const std::wstring& dir) {
  std::vector<std::wstring> out;
  std::error_code code;
  fs::recursive_directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied,
                                      code);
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

bool writePng(const std::wstring& path, const std::vector<unsigned char>& rgba, int width,
              int height) {
  if (width <= 0 || height <= 0) return false;
  if (rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) return false;
  if (rgba.empty()) return false;

  // 原始扫描线：每行前面加 filter 字节 0
  std::vector<unsigned char> raw;
  raw.reserve(static_cast<size_t>(height) * (static_cast<size_t>(width) * 4 + 1));
  for (int y = 0; y < height; ++y) {
    raw.push_back(0);
    const unsigned char* row = rgba.data() + static_cast<size_t>(y) * width * 4;
    raw.insert(raw.end(), row, row + static_cast<size_t>(width) * 4);
  }

  // zlib：全部使用 stored 块，避免引入第三方压缩库
  std::vector<unsigned char> zlibStream;
  zlibStream.push_back(0x78);
  zlibStream.push_back(0x01);
  size_t offset = 0;
  while (offset < raw.size()) {
    size_t chunk = raw.size() - offset;
    if (chunk > 65535) chunk = 65535;
    bool final = offset + chunk >= raw.size();
    zlibStream.push_back(static_cast<unsigned char>(final ? 1 : 0));
    zlibStream.push_back(static_cast<unsigned char>(chunk & 0xFF));
    zlibStream.push_back(static_cast<unsigned char>((chunk >> 8) & 0xFF));
    zlibStream.push_back(static_cast<unsigned char>((~chunk) & 0xFF));
    zlibStream.push_back(static_cast<unsigned char>(((~chunk) >> 8) & 0xFF));
    zlibStream.insert(zlibStream.end(), raw.begin() + offset, raw.begin() + offset + chunk);
    offset += chunk;
    if (final) break;
  }
  uint32_t adlerA = 1, adlerB = 0;
  for (unsigned char c : raw) {
    adlerA = (adlerA + c) % 65521;
    adlerB = (adlerB + adlerA) % 65521;
  }
  pushBe32(zlibStream, (adlerB << 16) | adlerA);

  std::vector<unsigned char> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<unsigned char> ihdr;
  pushBe32(ihdr, static_cast<uint32_t>(width));
  pushBe32(ihdr, static_cast<uint32_t>(height));
  ihdr.push_back(8);   // bit depth
  ihdr.push_back(6);   // color type: RGBA
  ihdr.push_back(0);
  ihdr.push_back(0);
  ihdr.push_back(0);
  pushChunk(png, "IHDR", ihdr);
  pushChunk(png, "IDAT", zlibStream);
  pushChunk(png, "IEND", {});

  ensureDir(parentDir(path));
  std::ofstream stream(fs::path(path), std::ios::binary | std::ios::trunc);
  if (!stream) return false;
  stream.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  return static_cast<bool>(stream);
}

bool extractIconPng(const std::wstring& source, const std::wstring& outPath, int size) {
  HICON icon = nullptr;

  HICON candidates[4] = {nullptr, nullptr, nullptr, nullptr};
  int sizes[4] = {size, 128, 64, 32};
  for (int i = 0; i < 4; ++i) {
    if (sizes[i] <= 0) continue;
    HICON found = nullptr;
    UINT count = PrivateExtractIconsW(source.c_str(), 0, sizes[i], sizes[i], &found, nullptr, 1, 0);
    if (count > 0 && found) {
      candidates[i] = found;
      if (!icon) icon = found;
    }
  }
  if (!icon) {
    // 目录或特殊文件：退回系统文件夹图标
    SHFILEINFOW info{};
    if (SHGetFileInfoW(source.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON)) {
      icon = info.hIcon;
    }
  }
  if (!icon) return false;

  int target = size;
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = target;
  bmi.bmiHeader.biHeight = -target;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* pixels = nullptr;
  HDC screen = GetDC(nullptr);
  HDC memory = CreateCompatibleDC(screen);
  HBITMAP bitmap = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &pixels, nullptr, 0);
  bool ok = false;
  if (bitmap && pixels) {
    HGDIOBJ old = SelectObject(memory, bitmap);
    std::vector<unsigned char> rgba(static_cast<size_t>(target) * target * 4, 0);
    std::memset(pixels, 0, rgba.size());
    DrawIconEx(memory, 0, 0, icon, target, target, 0, nullptr, DI_NORMAL);

    unsigned char* source32 = static_cast<unsigned char*>(pixels);
    for (size_t i = 0; i < rgba.size(); i += 4) {
      rgba[i + 0] = source32[i + 2];
      rgba[i + 1] = source32[i + 1];
      rgba[i + 2] = source32[i + 0];
      rgba[i + 3] = source32[i + 3];
    }
    ok = writePng(outPath, rgba, target, target);
    SelectObject(memory, old);
  }
  if (bitmap) DeleteObject(bitmap);
  DeleteDC(memory);
  ReleaseDC(nullptr, screen);

  if (icon) DestroyIcon(icon);
  for (HICON candidate : candidates) {
    if (candidate && candidate != icon) DestroyIcon(candidate);
  }
  return ok;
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

bool shellRunElevatedHidden(const std::wstring& file, const std::wstring& args,
                            const std::wstring& cwd) {
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.lpVerb = L"open";
  info.lpFile = file.c_str();
  info.lpParameters = args.empty() ? nullptr : args.c_str();
  info.lpDirectory = cwd.empty() ? nullptr : cwd.c_str();
  info.nShow = SW_HIDE;
  if (!ShellExecuteExW(&info)) return false;
  if (info.hProcess) CloseHandle(info.hProcess);
  return true;
}

HANDLE shellExecute(const std::wstring& file, const std::wstring& args, const std::wstring& cwd,
                    std::wstring* error) {
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.lpVerb = L"open";
  info.lpFile = file.c_str();
  info.lpParameters = args.empty() ? nullptr : args.c_str();
  info.lpDirectory = cwd.empty() ? nullptr : cwd.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&info)) {
    if (error) *error = errorText(GetLastError());
    return nullptr;
  }
  return info.hProcess;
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
