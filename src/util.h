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
std::vector<std::wstring> listFilesRecursive(const std::wstring& dir);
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

bool writePng(const std::wstring& path, const std::vector<unsigned char>& rgba, int width, int height);
bool extractIconPng(const std::wstring& source, const std::wstring& outPath, int size);

// Shell 集成
bool shellOpen(const std::wstring& target, std::wstring* error);
bool shellOpenUrl(const std::wstring& url, std::wstring* error);
bool shellReveal(const std::wstring& path);
bool shellRunElevatedHidden(const std::wstring& file, const std::wstring& args, const std::wstring& cwd);
HANDLE shellExecute(const std::wstring& file, const std::wstring& args, const std::wstring& cwd,
                    std::wstring* error);

// 子进程
HANDLE spawnProcess(const std::wstring& exe, const std::wstring& arguments, const std::wstring& cwd,
                    bool hidden, HANDLE stdioWrite);
bool waitExit(HANDLE process, DWORD timeoutMs, DWORD* exitCode);

const wchar_t* const kAppName = L"清砚";
const wchar_t* const kWindowClass = L"QingYanLauncherWindow";

}  // namespace qy
