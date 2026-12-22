// 路径、文本、日志、图标与进程等 Win32 基础设施。
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace qy {

std::wstring toWide(const std::string& utf8);
std::string toUtf8(const std::wstring& wide);

bool pathExists(const std::wstring& path);
bool dirExists(const std::wstring& path);
bool fileExists(const std::wstring& path);
bool ensureDir(const std::wstring& path);
bool removeTree(const std::wstring& path);
bool copyFileTo(const std::wstring& from, const std::wstring& to);

std::string readTextFile(const std::wstring& path);
bool writeTextFile(const std::wstring& path, const std::string& content);

std::vector<std::wstring> listSubDirectories(const std::wstring& dir);
std::vector<std::wstring> listFiles(const std::wstring& dir);  // 仅一层
size_t fileSize(const std::wstring& path);

std::wstring fileName(const std::wstring& path);
std::wstring fileStem(const std::wstring& path);
std::wstring fileExtension(const std::wstring& path);  // 小写、不含点
std::wstring parentDir(const std::wstring& path);
std::wstring joinPath(const std::wstring& a, const std::wstring& b);
std::wstring absolutePath(const std::wstring& path);
std::wstring exeDir();
std::wstring appDataDir();

std::string nowIso();
std::string randomId();

void appendLog(const std::wstring& dir, const std::string& name, const std::string& message);
void appendLogF(const std::wstring& dir, const std::string& name, const char* format, ...);

std::string base64Encode(const std::vector<unsigned char>& bytes);
bool readFileBytes(const std::wstring& path, std::vector<unsigned char>* out);

// 图标统一走 WIC：解码 PNG/JPG/ICO 后等比缩小再编码成 PNG。
// 大图（1024px 原画）直接 base64 传输会让每次 launcher:list 付出十几 MB 代价，
// 所以缓存到磁盘时一律压到 128px。
bool scaleImageToPng(const std::wstring& source, const std::wstring& outPath, int size);
bool extractIconPng(const std::wstring& source, const std::wstring& outPath, int size);

// 把一张图片（PNG/JPG/ICO）打包成多尺寸 ICO（16/24/32/48/64/128/256）。
// 每帧是 32bpp BGRA + AND 掩码，窗口大图标和托盘小图标都能各取所需，避免单尺寸缩放发糊。
bool writeIcoFromImage(const std::wstring& source, const std::wstring& outPath);

// Shell 集成
bool shellOpen(const std::wstring& target, std::wstring* error);
bool shellOpenUrl(const std::wstring& url, std::wstring* error);
bool shellReveal(const std::wstring& path);

// 开机启动：写/删 HKCU\Software\Microsoft\Windows\CurrentVersion\Run 下的同名值。
// command 是完整命令行（exe 路径 + 参数），启用时原样写入，不依赖启动文件夹的 .lnk。
bool setAutoStart(bool enabled, const std::wstring& command, std::wstring* error);
bool isAutoStartEnabled();

// 子进程
HANDLE spawnProcess(const std::wstring& exe, const std::wstring& arguments, const std::wstring& cwd,
                    bool hidden, HANDLE stdioWrite);
bool waitExit(HANDLE process, DWORD timeoutMs, DWORD* exitCode);

const wchar_t* const kAppName = L"清砚";
const wchar_t* const kWindowClass = L"QingYanLauncherWindow";

}  // namespace qy
