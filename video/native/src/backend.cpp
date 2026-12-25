// 后端：进程、Cookie 扫描、yt-dlp / Playwright 调用、WinHTTP 多线程下载、ffmpeg 合成
#include "app.h"
#include "json.h"

#include <winhttp.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <deque>
#include <functional>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <ctime>
#include <wctype.h>

const wchar_t *QUALITY_NAMES[6] = {
    L"最高画质（自动降级）", L"1080p", L"720p", L"480p", L"360p", L"最低画质"
};
const int THREAD_COUNTS[6] = { 1, 2, 4, 8, 16, 32 };

int g_platform = PLAT_BILI;
int g_qualityIdx = 0;
int g_threadsIdx = 3;
BOOL g_subs = TRUE;
BOOL g_images = TRUE;
std::wstring g_outDir;
std::wstring g_ytdlpVer, g_ffmpegPath;
BOOL g_ytdlpOk = FALSE, g_ffmpegOk = FALSE;
BOOL g_downloading = FALSE, g_stopping = FALSE;
double g_progress = 0;
std::wstring g_statusText = L"就绪";
CookieInfo g_cookie;
long long g_lastScanTick = 0;

HWND g_hwnd = NULL;
static HWND g_evtHwnd = NULL;
static std::mutex g_evtMutex;
static std::deque<Event> g_evts;
#define WM_APP_EVENT (WM_APP + 1)

static std::mutex g_procMutex;
static HANDLE g_activeProcess = NULL;
static std::atomic<bool> g_stopFlag(false);
/* Cookie 扫描结果在线程间传递：worker 只写缓存 + 挂起待应用结果（持锁），
   g_cookie 等 UI 状态一律由主线程在 backendDrain(EV_COOKIE) 里落盘，避免数据竞争 */
static std::mutex g_cookieMutex;
static std::wstring g_cookieJson;
static long long g_cookieTs = 0;      // 扫描结果时刻（毫秒）
static bool g_cookiePending = false;
static std::atomic<bool> g_scanningCookie(false);

// ==================================================================== 基础工具

std::string toUtf8(const std::wstring &s)
{
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0, NULL, NULL);
    std::string out;
    out.resize(n);
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, NULL, NULL);
    return out;
}

std::wstring toWide(const std::string &s)
{
    if (s.empty()) return std::wstring();
    /* 子进程管道输出不一定是 UTF-8：yt-dlp / Python 经管道输出时在中文系统上
       默认用系统 ANSI（GBK）。先按 UTF-8 严格解码，失败再退回 ANSI，避免乱码 */
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), (int)s.size(), NULL, 0);
    if (n <= 0) {
        cp = CP_ACP;
        n = MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), NULL, 0);
    }
    if (n <= 0) return std::wstring();
    std::wstring out;
    out.resize(n);
    MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), &out[0], n);
    return out;
}

std::wstring pathJoin(const std::wstring &a, const std::wstring &b)
{
    if (a.empty()) return b;
    if (b.empty()) return a;
    std::wstring r = a;
    wchar_t last = r[r.size() - 1];
    if (last != L'\\' && last != L'/') r += L'\\';
    r += b;
    return r;
}

BOOL pathExists(const std::wstring &p)
{
    if (p.empty()) return FALSE;
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring readTextFile(const std::wstring &path)
{
    std::ifstream in(toUtf8(path), std::ios::binary);
    if (!in) return std::wstring();
    std::stringstream ss;
    ss << in.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
        (unsigned char)s[2] == 0xBF)
        s = s.substr(3);
    return toWide(s);
}

std::wstring safeName(const std::wstring &s)
{
    std::wstring t;
    for (wchar_t c : s) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' ||
            c == L'<' || c == L'>' || c == L'|' || c == L'\r' || c == L'\n' || c == L'\t')
            continue;
        t.push_back(c);
    }
    while (!t.empty() && (t.back() == L' ' || t.back() == L'.')) t.pop_back();
    int i = 0;
    while (i < (int)t.size() && t[i] == L' ') i++;
    t = t.substr(i);
    if ((int)t.size() > 50) t = t.substr(0, 50);
    while (!t.empty() && (t.back() == L' ' || t.back() == L'.')) t.pop_back();
    return t;
}

std::wstring appDir(void)
{
    static std::wstring cached;
    if (!cached.empty()) return cached;
    wchar_t buf[MAX_PATH * 2];
    GetModuleFileNameW(NULL, buf, MAX_PATH * 2);
    std::wstring dir = buf;
    size_t p = dir.find_last_of(L'\\');
    if (p != std::wstring::npos) dir = dir.substr(0, p);

    std::wstring cur = dir;
    for (int i = 0; i < 4 && !cur.empty(); i++) {
        if (pathExists(pathJoin(cur, L"native\\src\\backend.cpp")) ||
            pathExists(pathJoin(cur, L"playwright_parser.py")) || pathExists(pathJoin(cur, L"tools"))){
            cached = cur;
            return cached;
        }
        size_t q = cur.find_last_of(L'\\');
        if (q == std::wstring::npos) break;
        cur = cur.substr(0, q);
    }
    /* 默认：exe 在 video\bin\ 下 */
    if (_wcsicmp(dir.substr(dir.find_last_of(L'\\') + 1).c_str(), L"bin") == 0) {
        size_t q = dir.find_last_of(L'\\');
        if (q != std::wstring::npos) cached = dir.substr(0, q);
        else cached = dir;
    } else {
        cached = dir;
    }
    return cached;
}

std::wstring runtimePython(void)
{
    static std::wstring cached;
    if (!cached.empty()) return cached;
    std::wstring root = appDir();
    size_t p = root.find_last_of(L'\\');
    std::wstring parent = p == std::wstring::npos ? root : root.substr(0, p);
    std::vector<std::wstring> c = {
        pathJoin(parent, L"runtime\\python\\python.exe"),
        pathJoin(root, L"runtime\\python\\python.exe"),
        pathJoin(appDir(), L"..\\runtime\\python\\python.exe"),
    };
    for (auto &x : c) {
        wchar_t full[MAX_PATH * 2];
        if (GetFullPathNameW(x.c_str(), MAX_PATH * 2, full, NULL) && pathExists(full)) {
            cached = full;
            return cached;
        }
    }
    cached = L"python.exe";
    return cached;
}

static bool findFfmpegIn(const std::wstring &dir, int depth, std::wstring &out)
{
    if (depth > 4) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pathJoin(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring full = pathJoin(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (findFfmpegIn(full, depth + 1, out)) { found = true; break; }
        } else if (_wcsicmp(fd.cFileName, L"ffmpeg.exe") == 0) {
            out = full;
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

std::wstring ffmpegExe(void)
{
    static std::wstring cached;
    static BOOL done = FALSE;
    if (done) return cached;
    done = TRUE;
    std::wstring t = pathJoin(appDir(), L"tools\\ffmpeg\\ffmpeg.exe");
    if (pathExists(t)) { cached = t; return cached; }
    std::wstring found;
    if (findFfmpegIn(pathJoin(appDir(), L"tools"), 0, found)) { cached = found; return cached; }
    wchar_t pathBuf[32768];
    if (SearchPathW(NULL, L"ffmpeg.exe", NULL, 32768, pathBuf, NULL)) {
        cached = pathBuf;
        return cached;
    }
    cached = L"ffmpeg.exe";
    return cached;
}

std::wstring dirOf(const std::wstring &p)
{
    size_t q = p.find_last_of(L'\\');
    if (q == std::wstring::npos) return L".";
    return p.substr(0, q);
}

void ensureDir(const std::wstring &path)
{
    if (path.empty()) return;
    if (pathExists(path)) return;
    std::wstring parent = dirOf(path);
    if (parent != path && !parent.empty()) ensureDir(parent);
    CreateDirectoryW(path.c_str(), NULL);
}

static void removeDir(const std::wstring &path)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pathJoin(path, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring full = pathJoin(path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) removeDir(full);
            else DeleteFileW(full.c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(path.c_str());
}

static std::wstring quoteArg(const std::wstring &s)
{
    if (s.find_first_of(L" \t\"") == std::wstring::npos) return s;
    std::wstring out = L"\"";
    for (wchar_t c : s) {
        if (c == L'"') out += L"\\\"";
        else out += c;
    }
    out += L"\"";
    return out;
}

static std::vector<std::wstring> splitLines(const std::wstring &s)
{
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (c == L'\r' || c == L'\n') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

static std::wstring trimWs(std::wstring s)
{
    int i = 0, j = (int)s.size();
    while (i < j && (s[i] == L' ' || s[i] == L'\t')) i++;
    while (j > i && (s[j - 1] == L' ' || s[j - 1] == L'\t' || s[j - 1] == L'\r')) j--;
    return s.substr(i, j - i);
}

// ==================================================================== 事件

void backendPost(const Event &e)
{
    {
        std::lock_guard<std::mutex> lk(g_evtMutex);
        g_evts.push_back(e);
        if (g_evts.size() > 20000) g_evts.erase(g_evts.begin(), g_evts.begin() + 10000);
    }
    if (g_evtHwnd) PostMessageW(g_evtHwnd, WM_APP_EVENT, 0, 0);
}

static void postLog(const std::wstring &text, int kind)
{
    Event e;
    e.type = EV_LOG;
    e.text = text;
    e.kind = kind;
    backendPost(e);
}

static void postProgress(double pct, const std::wstring &label)
{
    Event e;
    e.type = EV_PROGRESS;
    e.pct = pct;
    e.label = label;
    backendPost(e);
}

// ==================================================================== 日志清理

static std::wstring cleanLog(std::wstring s)
{
    std::wstring out;
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = s[i];
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) i++;
            continue;
        }
        if (c == 0xFE0F) continue;
        if (c >= 0x2600 && c <= 0x27BF) continue;
        if (c >= 0x2B00 && c <= 0x2BFF) continue;
        if (c == 0x21B3) { out += L"->"; continue; }   /* ↳ */
        if (c == 0x2022) { out += L"-"; continue; }
        out.push_back(c);
    }
    return out;
}

static std::wstring replaceAll(std::wstring s, const std::wstring &from, const std::wstring &to)
{
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::wstring::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

static std::wstring translateLog(const std::wstring &raw)
{
    std::wstring s = trimWs(raw);
    s = replaceAll(s, L"[BiliBili]", L"【B站】");
    s = replaceAll(s, L"[Douyin]", L"【抖音】");
    s = replaceAll(s, L"[info] ", L"");
    s = replaceAll(s, L"[download] ", L"");
    s = replaceAll(s, L"[Merger] ", L"");
    s = replaceAll(s, L"[ffmpeg] ", L"");
    s = replaceAll(s, L"[youtube] ", L"【YouTube】");
    s = replaceAll(s, L"[generic] ", L"【通用】");
    s = replaceAll(s, L"Downloading webpage", L"正在获取网页...");
    s = replaceAll(s, L"Extracting videos in anthology", L"正在解析合集...");
    s = replaceAll(s, L"Downloading wbi sign", L"正在获取签名...");
    s = replaceAll(s, L"Downloading video formats", L"正在获取视频格式...");
    s = replaceAll(s, L"Extracting chapters", L"正在提取章节...");
    s = replaceAll(s, L"Extracting URL", L"正在解析链接");
    s = replaceAll(s, L"Downloading 1 format", L"下载 1 个格式");
    s = replaceAll(s, L"Merging formats", L"正在合并视频和音频");
    s = replaceAll(s, L"Deleting original file", L"清理临时文件");
    s = replaceAll(s, L"Destination:", L"保存路径：");
    s = replaceAll(s, L"you have to become a premium member", L"需要开通大会员");
    s = replaceAll(s, L"premium member", L"大会员");
    s = replaceAll(s, L"need cookies", L"需要导入 Cookie");
    s = replaceAll(s, L"Required format is not available", L"请求的格式不可用");
    s = replaceAll(s, L"use --list-formats", L"可用格式请用 --list-formats 查看");
    s = replaceAll(s, L"ERROR:", L"× ");
    s = replaceAll(s, L"WARNING:", L"! ");
    s = replaceAll(s, L"pass -k to keep", L"（可加 -k 保留原文件）");
    s = replaceAll(s, L"\n", L" ");
    return cleanLog(s);
}

// ==================================================================== 子进程

static void closeHandle(HANDLE &h)
{
    if (h && h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = NULL; }
}

static BOOL spawnWithPipes(const std::wstring &cmd, const std::wstring &cwd,
                           HANDLE &outR, HANDLE &errR, PROCESS_INFORMATION &pi)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE outW = NULL, errW = NULL;
    STARTUPINFOW si;
    std::wstring cmdline = cmd;
    std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
    buf.push_back(0);

    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&outR, &outW, &sa, 0)) return FALSE;
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&errR, &errW, &sa, 0)) {
        closeHandle(outR); closeHandle(outW);
        return FALSE;
    }
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = NULL;
    si.hStdOutput = outW;
    si.hStdError = errW;

    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(NULL, buf.data(), NULL, NULL, TRUE, CREATE_NO_WINDOW,
                             NULL, cwd.empty() ? NULL : cwd.c_str(), &si, &pi);
    closeHandle(outW);
    closeHandle(errW);
    if (!ok) {
        closeHandle(outR);
        closeHandle(errR);
        return FALSE;
    }
    return TRUE;
}

static void readPipeLines(HANDLE h, const std::atomic<bool> &stopRead,
                          std::function<void(const std::string &)> onLine)
{
    char buf[8192];
    std::string pending;
    DWORD got = 0;
    auto feed = [&](const char *data, DWORD n) {
        for (DWORD i = 0; i < n; i++) {
            char c = data[i];
            if (c == '\n' || c == '\r') {
                if (!pending.empty()) { onLine(pending); pending.clear(); }
            } else if (pending.size() < 4096) {
                pending.push_back(c);
            }
        }
    };
    /* 用 PeekNamedPipe 轮询而不是阻塞 ReadFile：子进程退出后主线程置 stopRead，
       读线程能自己把管道里剩余数据读完再退出，不会出现「主线程关句柄时读线程还阻塞在 ReadFile」 */
    while (true) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) break;   /* 写端全部关闭，管道已断 */
        if (avail == 0) {
            if (stopRead.load()) break;
            Sleep(8);
            continue;
        }
        DWORD want = avail > (DWORD)sizeof(buf) ? (DWORD)sizeof(buf) : avail;
        if (!ReadFile(h, buf, want, &got, NULL) || got == 0) break;
        feed(buf, got);
    }
    if (!pending.empty()) { onLine(pending); pending.clear(); }
}

// 返回：进程退出码；-1 启动失败；-2 超时/被中止
static int runChild(const std::wstring &cmd, const std::wstring &cwd,
                    std::function<void(const std::string &, bool)> onLine,
                    std::wstring *stdOutAll, int timeoutMs, std::wstring *errTail)
{
    HANDLE outR = NULL, errR = NULL;
    PROCESS_INFORMATION pi;
    int rc = -1;
    std::thread t1, t2;
    std::atomic<bool> stopRead(false);
    std::mutex textMutex;
    std::string outText, errText;
    DWORD start = GetTickCount();

    if (!spawnWithPipes(cmd, cwd, outR, errR, pi)) return -1;

    {
        std::lock_guard<std::mutex> lk(g_procMutex);
        g_activeProcess = pi.hProcess;
    }

    t1 = std::thread([&]() {
        readPipeLines(outR, stopRead, [&](const std::string &line) {
            {
                std::lock_guard<std::mutex> lk(textMutex);
                outText += line;
                outText += "\n";
            }
            if (onLine) onLine(line, false);
        });
    });
    t2 = std::thread([&]() {
        readPipeLines(errR, stopRead, [&](const std::string &line) {
            {
                std::lock_guard<std::mutex> lk(textMutex);
                errText += line;
                errText += "\n";
            }
            if (onLine) onLine(line, true);
        });
    });

    while (true) {
        DWORD w = WaitForSingleObject(pi.hProcess, 100);
        if (w == WAIT_OBJECT_0) break;
        if (g_stopFlag.load()) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            rc = -2;
            break;
        }
        if (timeoutMs > 0 && (DWORD)(GetTickCount() - start) > (DWORD)timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            rc = -2;
            break;
        }
    }

    if (rc != -2) {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = (int)code;
    }

    /* 先让读线程收尾并 join，再关闭读端句柄；直接关正在被阻塞读的句柄是未定义行为 */
    stopRead = true;
    if (t1.joinable()) t1.join();
    if (t2.joinable()) t2.join();
    closeHandle(outR);
    closeHandle(errR);

    {
        std::lock_guard<std::mutex> lk(g_procMutex);
        if (g_activeProcess == pi.hProcess) g_activeProcess = NULL;
    }

    {
        std::lock_guard<std::mutex> lk(textMutex);
        if (stdOutAll) *stdOutAll = toWide(outText);
        if (errTail) *errTail = toWide(errText);
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return rc;
}

static std::wstring pythonCmd(void)
{
    return quoteArg(runtimePython());
}

/* yt-dlp 单文件版：自带解释器，不再依赖 runtime\python */
std::wstring ytdlpExe(void)
{
    static std::wstring cached;
    if (!cached.empty()) return cached;
    std::vector<std::wstring> c = {
        pathJoin(appDir(), L"tools\\yt-dlp.exe"),
        pathJoin(appDir(), L"tools\\yt-dlp\\yt-dlp.exe"),
        pathJoin(appDir(), L"yt-dlp.exe"),
    };
    for (auto &x : c) {
        if (pathExists(x)) {
            cached = x;
            return cached;
        }
    }
    cached = L"yt-dlp.exe";
    return cached;
}

// ==================================================================== HTTP

struct UrlParts {
    std::wstring host, path, port, scheme;
    int portNum = 0;
    bool https = true;
    std::wstring userInfo;
};

static bool crackUrl(const std::wstring &url, UrlParts &parts)
{
    URL_COMPONENTS uc;
    wchar_t host[256] = {0}, path[4096] = {0}, extra[2048] = {0}, scheme[32] = {0};
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = 4095;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2047;
    uc.lpszScheme = scheme; uc.dwSchemeLength = 31;

    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) {
        /* 常见情况：WinHttpCrackUrl 对没有 scheme 的串失败，这里只接受完整 URL */
        return false;
    }
    parts.host = host;
    parts.path = path;
    parts.path += extra;
    parts.portNum = uc.nPort;
    parts.https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    parts.scheme = scheme;
    return !parts.host.empty();
}

static std::wstring defaultUA(void)
{
    return L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
}

static std::wstring headersText(const std::wstring &referer, const std::wstring &cookie,
                                const std::wstring &range)
{
    std::wstring h;
    h += L"User-Agent: " + defaultUA() + L"\r\n";
    h += L"Accept: */*\r\n";
    h += L"Accept-Language: zh-CN,zh;q=0.9\r\n";
    if (!referer.empty()) h += L"Referer: " + referer + L"\r\n";
    if (!cookie.empty()) h += L"Cookie: " + cookie + L"\r\n";
    if (!range.empty()) h += L"Range: " + range + L"\r\n";
    return h;
}

/* 一次 Range 探测：返回是否支持分块、总大小、最终 URL */
static bool probeRange(const std::wstring &url, const std::wstring &referer,
                       const std::wstring &cookie, long long *total, long long *status,
                       std::wstring *finalUrl)
{
    UrlParts p;
    *total = 0;
    *status = 0;
    if (!crackUrl(url, p)) return false;

    HINTERNET s = WinHttpOpen(L"LightningDL/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 8000, 8000, 8000, 12000);
    HINTERNET c = WinHttpConnect(s, p.host.c_str(), (INTERNET_PORT)p.portNum, 0);
    if (!c) { WinHttpCloseHandle(s); return false; }
    HINTERNET r = WinHttpOpenRequest(c, L"GET", p.path.c_str(), NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     p.https ? WINHTTP_FLAG_SECURE : 0);
    if (!r) { WinHttpCloseHandle(c); WinHttpCloseHandle(s); return false; }

    std::wstring hdrs = headersText(referer, cookie, L"bytes=0-0");
    WinHttpAddRequestHeaders(r, hdrs.c_str(), (DWORD)-1L,
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    BOOL ok = WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(r, NULL);

    if (ok) {
        DWORD code = 0, len = sizeof(code);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX);
        *status = (long long)code;

        wchar_t cr[256] = {0};
        DWORD crLen = sizeof(cr);
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                                cr, &crLen, WINHTTP_NO_HEADER_INDEX)) {
            size_t slash = wcsrchr(cr, L'/') ? (size_t)(wcsrchr(cr, L'/') - cr) : 0;
            if (slash && cr[slash + 1]) *total = _wtoi64(cr + slash + 1);
        }
        if (*total <= 0) {
            /* Content-Length 按字符串读再转 64 位：NUMBER 标志只给 DWORD，>4GB 会截断 */
            wchar_t clBuf[64] = {0};
            DWORD clLen = sizeof(clBuf);
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                    clBuf, &clLen, WINHTTP_NO_HEADER_INDEX) && clBuf[0])
                *total = _wtoi64(clBuf);
        }
        wchar_t finalBuf[4096] = {0};
        DWORD finalLen = sizeof(finalBuf);
        if (WinHttpQueryOption(r, WINHTTP_OPTION_URL, finalBuf, &finalLen))
            if (finalUrl) *finalUrl = finalBuf;
    }

    WinHttpCloseHandle(r);
    WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    if (!ok) return false;
    return (*status == 206 && *total > 0);
}

struct DownloadOpts {
    std::wstring referer;
    std::wstring cookie;
    int threads = 8;
    std::function<void(double, double, int, int)> onProgress;
    std::function<void(const std::wstring &)> onLog;
};

static std::atomic<int> g_activeThreads(0);
static std::mutex g_progMutex;
static long long g_progBytes = 0;

/* 单文件分块下载；成功返回 true */
static bool downloadChunkHttp(const std::wstring &url, long long start, long long end,
                              const std::wstring &partFile, const DownloadOpts &opt,
                              long long *counter, int retries)
{
    UrlParts p;
    if (!crackUrl(url, p)) return false;

    long long existing = 0;
    {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(partFile.c_str(), GetFileExInfoStandard, &fad))
            existing = ((long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    }
    long long actualStart = start + existing;
    if (actualStart > end) return true;

    wchar_t range[64];
    swprintf(range, 64, L"bytes=%lld-%lld", actualStart, end);

    HINTERNET s = WinHttpOpen(L"LightningDL/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    /* 接收超时 10s：分块流每个 64KB 读间隔足够宽松，同时保证点「停止」时
       worker 最多 10 秒就能退出（WinHttpReadData 是同步阻塞的） */
    WinHttpSetTimeouts(s, 8000, 10000, 10000, 10000);
    HINTERNET c = WinHttpConnect(s, p.host.c_str(), (INTERNET_PORT)p.portNum, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", p.path.c_str(), NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        p.https ? WINHTTP_FLAG_SECURE : 0)
                    : NULL;
    bool ok = false;

    if (r) {
        std::wstring hdrs = headersText(opt.referer, opt.cookie, range);
        WinHttpAddRequestHeaders(r, hdrs.c_str(), (DWORD)-1L,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        BOOL sent = WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (sent && WinHttpReceiveResponse(r, NULL)) {
            DWORD code = 0, len = sizeof(code);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX);
            if (code == 206) {
                HANDLE f = CreateFileW(partFile.c_str(),
                                       FILE_APPEND_DATA | GENERIC_WRITE, FILE_SHARE_READ,
                                       NULL, existing > 0 ? OPEN_ALWAYS : CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, NULL);
                if (f != INVALID_HANDLE_VALUE) {
                    BYTE buf[65536];
                    DWORD got = 0;
                    long long writtenTotal = 0;
                    ok = true;
                    while (!g_stopFlag.load() &&
                           WinHttpReadData(r, buf, sizeof(buf), &got) && got > 0) {
                        DWORD written = 0;
                        if (!WriteFile(f, buf, got, &written, NULL) || written != got) { ok = false; break; }
                        writtenTotal += got;
                        {
                            std::lock_guard<std::mutex> lk(g_progMutex);
                            g_progBytes += got;
                            if (counter) *counter += got;
                        }
                    }
                    CloseHandle(f);
                    /* 连接中断/超时/被停止时读循环会提前退出：必须校验本分块字节数写满才算成功，
                       否则既会丢数据，更会让 downloadMulti 以为全部成功而空等 30 分钟超时 */
                    if (ok) {
                        long long need = end - actualStart + 1;
                        if (g_stopFlag.load() || writtenTotal != need) ok = false;
                    }
                }
            }
        }
    }

    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);

    if (!ok && retries > 0 && !g_stopFlag.load())
        return downloadChunkHttp(url, start, end, partFile, opt, counter, retries - 1);
    return ok;
}

/* 分块下载监控线程：主流程里轮询字节数与速度 */
static bool downloadMulti(const std::wstring &url, const std::wstring &dest, long long total,
                          const DownloadOpts &opt, const std::wstring &finalUrl)
{
    (void)url;
    int threads = opt.threads < 1 ? 1 : opt.threads;
    if (threads > 32) threads = 32;
    long long minChunk = 1024 * 1024;
    int actual = (int)std::min<long long>(threads, std::max<long long>(1, total / minChunk));
    if (actual < 1) actual = 1;

    std::wstring tempDir = pathJoin(dirOf(dest), L".part_" + safeName(dest.substr(dest.find_last_of(L'\\') + 1)) +
                                            L"_" + std::to_wstring((long long)GetTickCount64()));
    ensureDir(tempDir);
    if (opt.onLog) opt.onLog(L"  -> 多线程分块下载: " + std::to_wstring(actual) + L" 线程 × " +
                             std::to_wstring((int)(total / 1024 / 1024 + 0.5)) + L"MB");

    long long chunkSize = (total + actual - 1) / actual;
    {
        std::lock_guard<std::mutex> lk(g_progMutex);
        g_progBytes = 0;
    }

    std::vector<std::thread> workers;
    std::atomic<int> failures(0);
    std::atomic<int> done(0);

    for (int i = 0; i < actual; i++) {
        long long start = (long long)i * chunkSize;
        long long end = std::min(start + chunkSize - 1, total - 1);
        wchar_t name[32];
        swprintf(name, 32, L"part_%04d", i);
        std::wstring part = pathJoin(tempDir, name);
        workers.emplace_back([&, start, end, part]() {
            if (!downloadChunkHttp(finalUrl, start, end, part, opt, NULL, 3))
                failures.fetch_add(1);
            done.fetch_add(1);
        });
    }

    long long lastBytes = 0;
    DWORD lastTick = GetTickCount();
    DWORD beganTick = lastTick;
    DWORD idleSince = lastTick;
    double speed = 0;
    bool okAll = false;
    while (true) {
        DWORD now = GetTickCount();
        long long bytes;
        {
            std::lock_guard<std::mutex> lk(g_progMutex);
            bytes = g_progBytes;
        }
        if (now - lastTick >= 200 || bytes >= total) {
            if (now > lastTick) {
                double dt = (now - lastTick) / 1000.0;
                speed = ((double)(bytes - lastBytes) / 1048576.0) / dt;
                lastTick = now;
                if (bytes != lastBytes) idleSince = now;
                lastBytes = bytes;
            }
        }
        if (opt.onProgress)
            opt.onProgress(std::min(99.0, total > 0 ? (double)bytes * 100.0 / total : 0),
                           speed, (int)workers.size(), actual);
        if (g_stopFlag.load()) break;

        {
            long long expected = 0;
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(pathJoin(tempDir, L"part_*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    expected += ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            if (failures.load() == 0 && expected >= total) { okAll = true; break; }
            /* 所有 worker 都已返回且没有失败计数，但落盘字节仍不足：立刻判失败，不再空等 30 分钟超时 */
            if (failures.load() == 0 && done.load() == actual && expected < total) break;
        }
        if (failures.load() > 0 && now - idleSince > 30000) break;
        if (now - beganTick > 1800000) break;
        Sleep(200);
    }
    /* 停止时最多等 worker 一轮读超时（10s）退出 */
    for (auto &t : workers) if (t.joinable()) t.join();

    if (g_stopFlag.load() || !okAll) {
        removeDir(tempDir);
        return false;
    }

    if (opt.onProgress) opt.onProgress(97, 0, 0, actual);
    if (opt.onLog) opt.onLog(L"  -> 合并 " + std::to_wstring(actual) + L" 个分块...");

    HANDLE out = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, NULL);
    if (out == INVALID_HANDLE_VALUE) { removeDir(tempDir); return false; }
    bool mergeOk = true;
    for (int i = 0; i < actual && mergeOk; i++) {
        wchar_t name[32];
        swprintf(name, 32, L"part_%04d", i);
        std::wstring part = pathJoin(tempDir, name);
        HANDLE in = CreateFileW(part.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (in == INVALID_HANDLE_VALUE) { mergeOk = false; break; }
        BYTE buf[65536];
        DWORD got = 0;
        while (ReadFile(in, buf, sizeof(buf), &got, NULL) && got > 0) {
            DWORD written = 0;
            if (!WriteFile(out, buf, got, &written, NULL) || written != got) { mergeOk = false; break; }
        }
        CloseHandle(in);
    }
    CloseHandle(out);
    removeDir(tempDir);

    if (mergeOk && opt.onProgress) opt.onProgress(100, 0, 0, actual);
    return mergeOk;
}

static bool downloadSingle(const std::wstring &url, const std::wstring &dest,
                           const DownloadOpts &opt, long long total)
{
    UrlParts p;
    if (!crackUrl(url, p)) return false;

    HINTERNET s = WinHttpOpen(L"LightningDL/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 8000, 10000, 10000, 10000);
    HINTERNET c = WinHttpConnect(s, p.host.c_str(), (INTERNET_PORT)p.portNum, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", p.path.c_str(), NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        p.https ? WINHTTP_FLAG_SECURE : 0) : NULL;
    bool ok = false;

    if (r) {
        std::wstring hdrs = headersText(opt.referer, opt.cookie, L"");
        WinHttpAddRequestHeaders(r, hdrs.c_str(), (DWORD)-1L,
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        if (WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(r, NULL)) {
            DWORD code = 0, len = sizeof(code);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX);
            if (code == 200 || code == 206) {
                HANDLE f = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, NULL);
                if (f != INVALID_HANDLE_VALUE) {
                    BYTE buf[65536];
                    DWORD got = 0;
                    long long received = 0;
                    DWORD lastTick = GetTickCount();
                    long long lastBytes = 0;
                    ok = true;
                    while (!g_stopFlag.load() &&
                           WinHttpReadData(r, buf, sizeof(buf), &got) && got > 0) {
                        DWORD written = 0;
                        if (!WriteFile(f, buf, got, &written, NULL) || written != got) { ok = false; break; }
                        received += got;
                        DWORD now = GetTickCount();
                        if (now - lastTick >= 200) {
                            double dt = (now - lastTick) / 1000.0;
                            double speed = dt > 0 ? ((double)(received - lastBytes) / 1048576.0) / dt : 0;
                            lastTick = now;
                            lastBytes = received;
                            if (opt.onProgress && total > 0)
                                opt.onProgress(std::min(99.0, (double)received * 100.0 / total), speed, 1, 1);
                        }
                    }
                    CloseHandle(f);
                    /* 中途断线/超时/被停止时读循环会提前退出：必须收满 total 字节才算成功，
                       否则半截文件会被当成下载完成 */
                    if (ok) {
                        if (g_stopFlag.load()) ok = false;
                        else if (total > 0 && received != total) ok = false;
                        else if (received <= 0) ok = false;
                    }
                }
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    if (ok && opt.onProgress) opt.onProgress(100, 0, 1, 1);
    return ok;
}

static bool downloadAny(const std::wstring &url, const std::wstring &dest, const DownloadOpts &opt)
{
    long long total = 0, status = 0;
    std::wstring finalUrl = url;
    bool range = probeRange(url, opt.referer, opt.cookie, &total, &status, &finalUrl);
    if (!range || total <= 0) {
        if (opt.onLog) opt.onLog(L"  -> 服务端不支持多线程分块，回退单线程下载");
        return downloadSingle(url, dest, opt, total);
    }
    if (total < 2 * 1024 * 1024) return downloadSingle(finalUrl, dest, opt, total);
    return downloadMulti(url, dest, total, opt, finalUrl);
}

// ==================================================================== URL 处理

static std::wstring lowerStr(std::wstring s)
{
    for (auto &c : s) c = towlower(c);
    return s;
}

static std::vector<std::wstring> extractUrls(const std::wstring &raw)
{
    std::vector<std::wstring> out;
    std::wstring u;
    bool inUrl = false;
    for (size_t i = 0; i < raw.size(); i++) {
        wchar_t c = raw[i];
        if (!inUrl) {
            if (c == L'h' || c == L'H') {
                /* 协议名不区分大小写：HTTPS:// 也算；"http://" 7 字符，"https://" 8 字符 */
                std::wstring head = lowerStr(raw.substr(i, 8));
                bool isHttp = head.compare(0, 7, L"http://") == 0;
                bool isHttps = head.compare(0, 8, L"https://") == 0;
                if (isHttp || isHttps) {
                    inUrl = true;
                    u.clear();
                    u.push_back(c);
                }
            }
            continue;
        }
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'`' || c == L'\'' ||
            c == L'"' || c == L'<' || c == L'>' || c == L'，' || c == L'。' || c == L'！' ||
            c == L'？' || c == L'、' || c == L'；' || c == L'：' ||
            /* 中文全角引号/括号：分享文案里很常见，如 看这个“https://b23.tv/xxx” */
            c == L'“' || c == L'”' || c == L'‘' || c == L'’' || c == L'（' || c == L'）' ||
            c == L'【' || c == L'】' || c == L'《' || c == L'》' || c == L'「' || c == L'」' ||
            c == L'『' || c == L'』' || c == L'〔' || c == L'〕') {
            inUrl = false;
            if (!u.empty()) out.push_back(u);
            u.clear();
        } else {
            u.push_back(c);
        }
    }
    if (inUrl && !u.empty()) out.push_back(u);
    if (out.empty()) {
        for (auto &line : splitLines(raw)) {
            std::wstring t = trimWs(line);
            if (!t.empty()) out.push_back(t);
        }
    }
    return out;
}

static bool isShortLink(const std::wstring &url)
{
    std::wstring lo = lowerStr(url);
    const wchar_t *hosts[] = { L"b23.tv", L"v.douyin.com", L"v.kuaishou.com", L"v.ks.com",
                               L"xhslink.com", L"bcy.net" };
    for (auto h : hosts) {
        std::wstring token = std::wstring(L"//") + h;
        size_t pos = lo.find(token);
        if (pos == std::wstring::npos) continue;
        size_t after = pos + token.size();
        if (after >= lo.size()) return true;
        wchar_t next = lo[after];
        if (next == L'/' || next == L'?' || next == L':' || next == L'#') return true;
    }
    return false;
}

static std::wstring resolveShortUrl(const std::wstring &url)
{
    std::wstring cur = url;
    for (int i = 0; i < 5; i++) {
        UrlParts p;
        if (!crackUrl(cur, p)) return url;
        HINTERNET s = WinHttpOpen(L"LightningDL/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s) return cur;
        WinHttpSetTimeouts(s, 5000, 5000, 5000, 5000);
        HINTERNET c = WinHttpConnect(s, p.host.c_str(), (INTERNET_PORT)p.portNum, 0);
        HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", p.path.c_str(), NULL, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            p.https ? WINHTTP_FLAG_SECURE : 0) : NULL;
        std::wstring next;
        if (r) {
            if (WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(r, NULL)) {
                wchar_t loc[4096] = {0};
                DWORD len = sizeof(loc);
                DWORD code = 0, clen = sizeof(code);
                WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &code, &clen, WINHTTP_NO_HEADER_INDEX);
                if (code >= 300 && code < 400 &&
                    WinHttpQueryHeaders(r, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                        loc, &len, WINHTTP_NO_HEADER_INDEX)) {
                    next = loc;
                }
            }
            WinHttpCloseHandle(r);
        }
        if (c) WinHttpCloseHandle(c);
        WinHttpCloseHandle(s);
        if (next.empty()) return cur;
        if (next.find(L"http") != 0) {
            std::wstring origin;
            size_t schemeEnd = cur.find(L"://");
            if (schemeEnd != std::wstring::npos) {
                size_t hostStart = schemeEnd + 3;
                size_t hostEnd = cur.find(L'/', hostStart);
                origin = hostEnd == std::wstring::npos ? cur : cur.substr(0, hostEnd);
            }
            next = origin + next;
        }
        cur = next;
    }
    return cur;
}

static std::wstring digitsAfter(const std::wstring &s, const std::wstring &key)
{
    size_t pos = s.find(key);
    if (pos == std::wstring::npos) return L"";
    pos += key.size();
    std::wstring out;
    while (pos < s.size() && s[pos] >= L'0' && s[pos] <= L'9') out.push_back(s[pos++]);
    return out;
}

static std::wstring alnumAfter(const std::wstring &s, const std::wstring &key)
{
    size_t pos = s.find(key);
    if (pos == std::wstring::npos) return L"";
    pos += key.size();
    std::wstring out;
    while (pos < s.size()) {
        wchar_t c = s[pos];
        if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
            c == L'-' || c == L'_')
            out.push_back(c);
        else break;
        pos++;
    }
    return out;
}

static std::wstring normalizeUrl(const std::wstring &raw)
{
    std::wstring url = trimWs(raw);
    std::wstring lo = lowerStr(url);
    if (lo.find(L"bilibili.com") != std::wstring::npos) return url;

    if (lo.find(L"douyin.com") != std::wstring::npos) {
        std::wstring modal = digitsAfter(lo, L"modal_id=");
        if (!modal.empty()) return L"https://www.douyin.com/video/" + modal;
        std::wstring id = digitsAfter(lo, L"/video/");
        if (id.empty()) id = digitsAfter(lo, L"/note/");
        if (id.empty()) id = digitsAfter(lo, L"/share/video/");
        if (id.empty()) id = digitsAfter(lo, L"item_id=");
        if (!id.empty()) return L"https://www.douyin.com/video/" + id;
        return url;
    }

    if (lo.find(L"kuaishou.com") != std::wstring::npos || lo.find(L"ks.com") != std::wstring::npos) {
        if (lo.find(L"short-video/") != std::wstring::npos) return url;
        std::wstring id = alnumAfter(lo, L"/photo/");
        if (id.empty()) id = alnumAfter(lo, L"/video/");
        if (id.empty()) id = alnumAfter(lo, L"/w/");
        if (!id.empty()) return L"https://www.kuaishou.com/short-video/" + id;
        return url;
    }

    if (lo.find(L"xiaohongshu.com") != std::wstring::npos) {
        std::wstring id = alnumAfter(lo, L"explore/");
        if (id.empty()) id = alnumAfter(lo, L"discovery/item/");
        if (id.empty()) id = alnumAfter(lo, L"/note/");
        if (!id.empty()) {
            std::wstring tok;
            size_t p = lo.find(L"xsec_token=");
            if (p != std::wstring::npos) {
                size_t e = url.find(L'&', p);
                tok = url.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
            }
            std::wstring u = L"https://www.xiaohongshu.com/explore/" + id;
            if (!tok.empty()) u += L"?" + tok;
            return u;
        }
        return url;
    }
    return url;
}

static std::wstring cookieHeaderFrom(const std::wstring &path)
{
    if (path.empty() || !pathExists(path)) return L"";
    std::wstring all = readTextFile(path);
    std::wstring out;
    for (auto &line : splitLines(all)) {
        /* 标准 cookies.txt 里 HttpOnly Cookie 写作 "#HttpOnly_.domain..."，不能当注释跳过 */
        if (line.compare(0, 10, L"#HttpOnly_") == 0) line = line.substr(10);
        else if (line.empty() || line[0] == L'#') continue;
        std::vector<std::wstring> parts;
        std::wstring cur;
        for (wchar_t c : line) {
            if (c == L'\t') { parts.push_back(cur); cur.clear(); }
            else cur.push_back(c);
        }
        parts.push_back(cur);
        if (parts.size() < 7) continue;
        if (!out.empty()) out += L"; ";
        out += parts[5] + L"=" + parts[6];
    }
    return out;
}

// ==================================================================== Cookie

struct CookieSummary {
    bool valid = false;
    bool hasLogin = false;
    int ok = 0, total = 0, fail = 0;
    bool appBound = false;      // Chrome 127+ App-Bound 加密（v20），外部无法解密
    int v20 = 0;                // 失败项中 v20 前缀的条数
    std::wstring cookiesTxt;
    long long importedAt = 0, earliestExpires = 0;
    bool bili = false, douyin = false, ks = false, xhs = false;
    std::wstring browser;
    std::vector<std::pair<std::wstring, std::wstring>> highValue;   // [platform] text, detail
    std::vector<std::pair<std::wstring, std::vector<std::wstring>>> domains;
};

/* worker 扫到的新 Cookie 摘要先挂起，由主线程 backendDrain 取出应用（见 g_cookieMutex） */
static CookieSummary g_pendingCookie;

static CookieSummary parseCookieJson(const std::wstring &json, const std::string &raw)
{
    CookieSummary cs;
    bool okFlag = false;
    qy::Json j = qy::Json::parse(raw, &okFlag);
    if (!okFlag) return cs;
    if (j.has("error")) return cs;
    cs.valid = true;
    cs.total = (int)j.numAt("total");
    cs.ok = (int)j.numAt("ok");
    cs.fail = (int)j.numAt("fail");
    cs.appBound = j.boolAt("appBound");
    cs.v20 = (int)j.numAt("v20");
    cs.hasLogin = j.boolAt("hasLogin");
    cs.cookiesTxt = toWide(j.strAt("cookiesTxt"));
    cs.importedAt = (long long)j.numAt("importedAt");
    cs.earliestExpires = (long long)j.numAt("earliestExpires");
    cs.browser = toWide(j.strAt("browser", "chrome"));
    const qy::Json *ls = j.find("loginStatus");
    if (ls && ls->isObject()) {
        cs.bili = ls->boolAt("bilibili");
        cs.douyin = ls->boolAt("douyin");
        cs.ks = ls->boolAt("kuaishou");
        cs.xhs = ls->boolAt("xiaohongshu");
    }
    const qy::Json *hv = j.find("highValue");
    if (hv && hv->isArray()) {
        for (auto &h : hv->items()) {
            std::wstring platform = toWide(h.strAt("platform"));
            std::wstring text = L"[" + platform + L"] " + toWide(h.strAt("domain")) + L" -> " +
                                toWide(h.strAt("name")) + L" = " + toWide(h.strAt("value"));
            cs.highValue.push_back({ platform, text });
        }
    }
    const qy::Json *dm = j.find("domains");
    if (dm && dm->isObject()) {
        for (auto &m : dm->members()) {
            std::vector<std::wstring> names;
            const qy::Json *nm = m.second.find("ok_names");
            int cnt = (int)m.second.numAt("ok_count");
            if (nm && nm->isArray()) {
                for (auto &x : nm->items()) if ((int)names.size() < 8) names.push_back(toWide(x.str()));
            }
            std::wstring head = toWide(m.first) + L"  -  " + std::to_wstring(cnt);
            names.insert(names.begin(), head);
            cs.domains.push_back({ toWide(m.first), names });
        }
    }
    (void)json;
    return cs;
}

static void applyCookieSummary(const CookieSummary &cs)
{
    g_cookie.valid = cs.valid;
    g_cookie.hasLogin = cs.hasLogin;
    g_cookie.ok = cs.ok;
    g_cookie.total = cs.total;
    g_cookie.cookiesTxt = cs.cookiesTxt;
    g_cookie.importedAt = cs.importedAt;
    g_cookie.earliestExpires = cs.earliestExpires;
    g_cookie.platBili = cs.bili;
    g_cookie.platDouyin = cs.douyin;
    g_cookie.platKs = cs.ks;
    g_cookie.platXhs = cs.xhs;
}

static void buildCookieReport(const CookieSummary &cs)
{
    g_modal.type = 1;
    g_modal.title = L"Cookie 导入报告";
    g_modal.lines.clear();
    if (cs.appBound && cs.ok == 0) {
        /* Chrome 127+ 的 App-Bound 加密：密钥受系统级服务保护，本地无法解密，
           这里不再上报「失败 63」这种看不出原因的统计，直接说明原因与替代方案 */
        g_modal.title = L"Chrome Cookie 无法直接解密";
        wchar_t sub[200];
        swprintf(sub, 200, L"chrome · %d 条 Cookie 全部是 v20 App-Bound 加密，0 条可解", cs.total);
        g_modal.sub = sub;
        g_modal.icon = 3;
        g_modal.lines.push_back({ L"Chrome 127 起启用了 App-Bound 加密：Cookie 密钥由 Chrome 经系统服务保管，", LK_LINE });
        g_modal.lines.push_back({ L"外部程序（本工具、yt-dlp 等）都无法解密本地 Cookies 库，不是数据库损坏。", LK_DIM });
        g_modal.lines.push_back({ L"", LK_DIM });
        g_modal.lines.push_back({ L"改用浏览器导出的 cookies.txt（约 30 秒）：", LK_ACCENT });
        g_modal.lines.push_back({ L"  1. 在 Chrome 安装扩展「Get cookies.txt LOCALLY」", LK_LINE });
        g_modal.lines.push_back({ L"  2. 打开已登录的 B站 / 抖音 页面，点扩展 → Export → 得到 cookies.txt", LK_LINE });
        g_modal.lines.push_back({ L"  3. 点下方「选择 cookies.txt…」选中刚导出的文件即可", LK_LINE });
        g_modal.lines.push_back({ L"  （也可把文件命名为 cookies.txt 放进 video 目录，下次自动加载）", LK_DIM });
        g_modal.lines.push_back({ L"", LK_DIM });
        g_modal.lines.push_back({ L"文件只在本机读取、用于携带登录态，不会上传。", LK_DIM });
        return;
    }
    wchar_t sub[160];
    swprintf(sub, 160, L"%ls  ·  总计 %d  ·  成功 %d  ·  失败 %d", cs.browser.c_str(), cs.total, cs.ok, cs.fail);
    g_modal.sub = sub;
    if (cs.total == 0) g_modal.icon = 2;
    else if (cs.fail == 0) g_modal.icon = 1;
    else g_modal.icon = (cs.ok > cs.fail) ? 2 : 3;
    if (!cs.highValue.empty()) {
        g_modal.lines.push_back({ L"高价值登录 Cookie", LK_ACCENT });
        for (size_t i = 0; i < cs.highValue.size() && i < 15; i++)
            g_modal.lines.push_back({ cs.highValue[i].second, LK_OK });
    }
    g_modal.lines.push_back({ L"", LK_DIM });
    g_modal.lines.push_back({ L"按域名分组", LK_ACCENT });
    for (auto &d : cs.domains) {
        if (d.second.empty()) continue;
        std::wstring head = d.second[0];
        g_modal.lines.push_back({ head, LK_LINE });
        if (d.second.size() > 1) {
            std::wstring keys = L"   ";
            for (size_t i = 1; i < d.second.size(); i++) {
                if (i > 1) keys += L", ";
                keys += d.second[i];
            }
            g_modal.lines.push_back({ keys, LK_DIM });
        }
    }
    if (g_modal.lines.empty())
        g_modal.lines.push_back({ L"没有从 Chrome 读取到任何 Cookie", LK_WARN });
}

// ---------------------------------------------------------------- 原生 Cookie 扫描
// 原来依赖 scan_cookies.py（pywin32 + Cryptodome + sqlite3），这里全部改成本地实现：
// 密钥：Local State 的 os_crypt.encrypted_key → DPAPI 解出 32 字节 AES key
// Cookie：v10/v11/v20/v21 = AES-256-GCM（BCrypt），其余 = DPAPI
// 读库：系统自带 winsqlite3.dll（Win10/11 内置，不用带 sqlite3 源码）

static std::vector<BYTE> b64Decode(const std::string &in)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<BYTE> out;
    out.reserve(in.size() * 3 / 4 + 4);
    int val = 0, bits = 0;
    for (char c : in) {
        if (c == '=' || c == '\r' || c == '\n' || c == ' ') continue;
        const char *p = strchr(tbl, c);
        if (!p || c == 0) continue;
        val = (val << 6) | (int)(p - tbl);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((BYTE)((val >> bits) & 0xFF));
        }
    }
    return out;
}

static bool dpapiDecrypt(const BYTE *data, size_t len, std::vector<BYTE> &out)
{
    if (!data || len == 0) return false;
    DATA_BLOB in, dec;
    in.cbData = (DWORD)len;
    in.pbData = (BYTE *)data;
    dec.pbData = NULL;
    dec.cbData = 0;
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, 0, &dec)) return false;
    out.assign(dec.pbData, dec.pbData + dec.cbData);
    LocalFree(dec.pbData);
    return out.size() > 0;
}

/* DPAPI BLOB 里可能带自定义头（DPAPI=5 字节 / APPB=8 字节），按 magic 出现的位置逐段试 */
static bool dpapiDecryptBlob(const BYTE *data, size_t len, std::vector<BYTE> &out)
{
    if (dpapiDecrypt(data, len, out)) return true;
    static const BYTE magic[4] = {0xd0, 0x8c, 0x9d, 0xdf};
    for (size_t off = 0; off + 8 <= len; off++) {
        if (memcmp(data + off + 4, magic, 4) != 0) continue;
        if (dpapiDecrypt(data + off, len - off, out)) return true;
    }
    for (size_t off = 0; off + 4 <= len; off++) {
        if (memcmp(data + off, magic, 4) != 0) continue;
        if (dpapiDecrypt(data + off, len - off, out)) return true;
    }
    return false;
}

static bool aesGcmDecrypt(const std::vector<BYTE> &key, const BYTE *nonce, const BYTE *ct,
                          size_t ctLen, const BYTE *tag, std::vector<BYTE> &out)
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_KEY_HANDLE hkey = NULL;
    bool ok = false;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, NULL, 0)))
        return false;
    if (!BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE,
                                          (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
                                          sizeof(BCRYPT_CHAIN_MODE_GCM), 0)))
        goto done;
    if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &hkey, NULL, 0, (PUCHAR)key.data(),
                                                   (ULONG)key.size(), 0)))
        goto done;
    {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = (PUCHAR)nonce;
        info.cbNonce = 12;
        info.pbTag = (PUCHAR)tag;
        info.cbTag = 16;
        ULONG outLen = 0;
        if (BCRYPT_SUCCESS(BCryptDecrypt(hkey, (PUCHAR)ct, (ULONG)ctLen, &info, NULL, 0, NULL,
                                         0, &outLen, 0))) {
            out.resize(outLen);
            if (BCRYPT_SUCCESS(BCryptDecrypt(hkey, (PUCHAR)ct, (ULONG)ctLen, &info, NULL, 0,
                                             out.data(), outLen, &outLen, 0))) {
                out.resize(outLen);
                ok = true;
            }
        }
    }
done:
    if (hkey) BCryptDestroyKey(hkey);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/* winsqlite3.dll 动态绑定：系统自带，免第三方依赖 */
struct Sqlite3Api {
    HMODULE mod = NULL;
    int (*open_v2)(const char *, void **, int, const char *) = NULL;
    int (*prepare_v2)(void *, const char *, int, void **, void **) = NULL;
    int (*step)(void *) = NULL;
    const unsigned char *(*column_blob)(void *, int) = NULL;
    int (*column_bytes)(void *, int) = NULL;
    long long (*column_int64)(void *, int) = NULL;
    int (*finalize)(void *) = NULL;
    int (*close)(void *) = NULL;

    bool load()
    {
        if (mod) return true;
        mod = LoadLibraryW(L"winsqlite3.dll");
        if (!mod) return false;
        open_v2 = (int (*)(const char *, void **, int, const char *))GetProcAddress(mod, "sqlite3_open_v2");
        prepare_v2 = (int (*)(void *, const char *, int, void **, void **))GetProcAddress(mod, "sqlite3_prepare_v2");
        step = (int (*)(void *))GetProcAddress(mod, "sqlite3_step");
        column_blob = (const unsigned char *(*)(void *, int))GetProcAddress(mod, "sqlite3_column_blob");
        column_bytes = (int (*)(void *, int))GetProcAddress(mod, "sqlite3_column_bytes");
        column_int64 = (long long (*)(void *, int))GetProcAddress(mod, "sqlite3_column_int64");
        finalize = (int (*)(void *))GetProcAddress(mod, "sqlite3_finalize");
        close = (int (*)(void *))GetProcAddress(mod, "sqlite3_close");
        return open_v2 && prepare_v2 && step && column_blob && column_bytes && column_int64 &&
               finalize && close;
    }
};

static std::vector<std::wstring> listSubDirs(const std::wstring &root)
{
    std::vector<std::wstring> dirs;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pathJoin(root, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return dirs;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            dirs.push_back(pathJoin(root, fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return dirs;
}

static std::wstring chromeUserDataDir(void)
{
    wchar_t buf[MAX_PATH * 2] = {0};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2) && buf[0]) {
        return pathJoin(pathJoin(std::wstring(buf), L"Google"), L"Chrome\\User Data");
    }
    return L"";
}

static std::wstring platformOf(const std::wstring &host)
{
    std::wstring h = lowerStr(host);
    if (h.find(L"bilibili") != std::wstring::npos) return L"bilibili";
    if (h.find(L"douyin") != std::wstring::npos) return L"douyin";
    if (h.find(L"kuaishou") != std::wstring::npos) return L"kuaishou";
    if (h.find(L"xiaohongshu") != std::wstring::npos) return L"xiaohongshu";
    if (h.find(L"github") != std::wstring::npos) return L"github";
    if (h.find(L"weibo") != std::wstring::npos) return L"weibo";
    return L"other";
}

/* Chrome 的 expires_utc：旧版 100ns FILETIME，新版 1μs，统一换算成 Unix 秒 */
static long long chromeExpiresToUnix(long long ft)
{
    if (ft <= 0) return 0;
    long long unix;
    if (ft > 15000000000000000LL) unix = ft / 10000000LL - 11644473600LL;
    else if (ft > 1000000000000LL) unix = ft / 1000000LL - 11644473600LL;
    else unix = ft;
    if (unix < 946684800LL || unix > 4102444800LL) return 0;
    return unix;
}

struct CookieRow {
    std::wstring domain, name, value, path;
    long long expires = 0;
    bool secure = false;
};

/* 解出 Cookie 明文原始字节（v10/v11/v20/v21 = AES-256-GCM，其余 = DPAPI）。
   不在函数内转宽字符：Chrome 130+ 的 v24 明文前有 32 字节 host_key 哈希前缀，
   必须先按字节剥离，再转字符串 */
static bool decryptCookieRaw(const std::vector<BYTE> &blob, const std::vector<BYTE> &key,
                             std::vector<BYTE> &out)
{
    if (blob.size() >= 3) {
        const BYTE *p = blob.data();
        std::string prefix((const char *)p, 3);
        if (prefix == "v10" || prefix == "v11" || prefix == "v20" || prefix == "v21") {
            if (blob.size() < 3 + 12 + 16) return false;
            const BYTE *nonce = p + 3;
            size_t ctLen = blob.size() - 3 - 12 - 16;
            const BYTE *ct = p + 3 + 12;
            const BYTE *tag = p + blob.size() - 16;
            return aesGcmDecrypt(key, nonce, ct, ctLen, tag, out) && !out.empty();
        }
    }
    return dpapiDecrypt(blob.data(), blob.size(), out);
}

/* 高价值登录态 Cookie 名（Chrome 库扫描和 cookies.txt 导入共用一份） */
static const std::set<std::wstring> g_hvNames = {
    L"SESSDATA", L"bili_jct", L"DedeUserID", L"ttwid", L"sessionid", L"sid_guard",
    L"did", L"passport_csrf_token", L"kuaishou_api_csrf_token", L"a1", L"web_session",
    L"webId", L"gid", L"customer-sso-cookie", L"logged_in", L"SUB", L"SUBP"};

/* 输出契约与 scan_cookies.py 完全一致，供 parseCookieJson 复用 */
static bool scanCookiesNative(std::wstring &err, std::string &jsonOut)
{
    std::wstring root = chromeUserDataDir();
    if (root.empty() || !pathExists(root)) {
        err = L"找不到 Chrome 用户目录";
        return false;
    }
    std::wstring lsPath = pathJoin(root, L"Local State");
    if (!pathExists(lsPath)) {
        err = L"Local State 缺失";
        return false;
    }

    // 1) Local State → 32 字节 AES key
    bool parsed = false;
    qy::Json ls = qy::Json::parse(toUtf8(readTextFile(lsPath)), &parsed);
    if (!parsed) {
        err = L"Local State 解析失败";
        return false;
    }
    std::vector<std::vector<BYTE>> keys;
    std::vector<std::string> keySources;
    const qy::Json *oc = ls.find("os_crypt");
    if (oc && oc->isObject()) {
        const char *names[] = {"encrypted_key", "app_bound_encrypted_key",
                               "aster_app_bound_encrypted_key"};
        for (const char *n : names) {
            std::string b64 = oc->strAt(n);
            if (b64.empty()) continue;
            std::vector<BYTE> raw = b64Decode(b64);
            std::vector<BYTE> key;
            if (dpapiDecryptBlob(raw.data(), raw.size(), key) && key.size() == 32) {
                keys.push_back(key);
                keySources.push_back(n);
            }
        }
    }
    if (keys.empty()) {
        err = L"未能从 Local State 解出 AES 密钥";
        return false;
    }

    // 2) 收集 Cookies 库并复制到临时文件（Chrome 运行时库被锁，且 WAL 里可能有新数据）
    std::vector<std::wstring> dbs;
    for (auto &profile : listSubDirs(root)) {
        std::wstring a = pathJoin(pathJoin(profile, L"Network"), L"Cookies");
        std::wstring b = pathJoin(profile, L"Cookies");
        if (pathExists(a)) dbs.push_back(a);
        else if (pathExists(b)) dbs.push_back(b);
    }
    if (dbs.empty()) {
        err = L"没有找到 Cookies 数据库";
        return false;
    }

    Sqlite3Api sqlite;
    if (!sqlite.load()) {
        err = L"系统缺少 winsqlite3.dll，无法读取 Cookies";
        return false;
    }

    wchar_t tempDir[MAX_PATH * 2] = {0};
    GetTempPathW(MAX_PATH * 2, tempDir);
    int total = 0, okCount = 0, failCount = 0, v20Count = 0;
    std::map<std::wstring, std::vector<std::wstring>> domainNames;
    std::map<std::wstring, int> domainFails;
    std::vector<CookieRow> all;
    std::vector<std::pair<std::wstring, std::wstring>> highValue;   // [platform] host|name=value
    long long earliest = 0;

    for (size_t di = 0; di < dbs.size(); di++) {
        std::wstring tmp = std::wstring(tempDir) + L"qy_cookies_" + std::to_wstring(GetCurrentProcessId()) +
                           L"_" + std::to_wstring(di) + L".db";
        DeleteFileW(tmp.c_str());
        if (!CopyFileW(dbs[di].c_str(), tmp.c_str(), FALSE)) continue;
        CopyFileW((dbs[di] + L"-wal").c_str(), (tmp + L"-wal").c_str(), FALSE);
        CopyFileW((dbs[di] + L"-shm").c_str(), (tmp + L"-shm").c_str(), FALSE);

        void *db = NULL;
        std::string path8 = toUtf8(tmp);
        if (sqlite.open_v2(path8.c_str(), &db, 0x00000001 /* READONLY */, NULL) != 0 || !db) {
            DeleteFileW(tmp.c_str());
            DeleteFileW((tmp + L"-wal").c_str());
            DeleteFileW((tmp + L"-shm").c_str());
            continue;
        }
        void *stmt = NULL;
        int dbVer = 0;
        {
            void *mstmt = NULL;
            const char *msql = "SELECT CAST(value AS INTEGER) FROM meta WHERE key='version'";
            if (sqlite.prepare_v2(db, msql, -1, &mstmt, NULL) == 0 && mstmt) {
                if (sqlite.step(mstmt) == 100) dbVer = (int)sqlite.column_int64(mstmt, 0);
                sqlite.finalize(mstmt);
            }
        }
        const char *sql =
            "SELECT host_key,name,encrypted_value,path,expires_utc,is_secure FROM cookies "
            "WHERE encrypted_value IS NOT NULL AND LENGTH(encrypted_value) > 15";
        if (sqlite.prepare_v2(db, sql, -1, &stmt, NULL) == 0 && stmt) {
            while (sqlite.step(stmt) == 100 /* ROW */) {
                total++;
                const unsigned char *hostP = sqlite.column_blob(stmt, 0);
                int hostLen = sqlite.column_bytes(stmt, 0);
                const unsigned char *nameP = sqlite.column_blob(stmt, 1);
                int nameLen = sqlite.column_bytes(stmt, 1);
                const unsigned char *evP = sqlite.column_blob(stmt, 2);
                int evLen = sqlite.column_bytes(stmt, 2);
                const unsigned char *pathP = sqlite.column_blob(stmt, 3);
                int pathLen = sqlite.column_bytes(stmt, 3);
                long long ft = sqlite.column_int64(stmt, 4);
                int secure = (int)sqlite.column_int64(stmt, 5);

                std::wstring host = toWide(std::string((const char *)hostP, hostLen > 0 ? hostLen : 0));
                std::wstring name = toWide(std::string((const char *)nameP, nameLen > 0 ? nameLen : 0));
                std::wstring cpath = toWide(std::string((const char *)pathP, pathLen > 0 ? pathLen : 0));
                std::vector<BYTE> blob((BYTE *)evP, (BYTE *)evP + (evLen > 0 ? evLen : 0));

                std::wstring plain;
                std::vector<BYTE> raw;
                bool ok = false;
                for (auto &k : keys) {
                    raw.clear();
                    if (decryptCookieRaw(blob, k, raw)) { ok = true; break; }
                }
                if (!ok) {
                    failCount++;
                    domainFails[host]++;
                    if (blob.size() >= 3) {
                        std::string prefix((const char *)blob.data(), 3);
                        if (prefix == "v20" || prefix == "v21") v20Count++;
                    }
                    continue;
                }
                /* Chrome 130+（Cookies 库 meta.version >= 24）：明文 = 32 字节 SHA256(host_key) + 值。
                   不剥离会把二进制垃圾混进 Cookie 值，导出的 cookies.txt 直接失效 */
                if (dbVer >= 24 && raw.size() > 32)
                    raw.erase(raw.begin(), raw.begin() + 32);
                if (!raw.empty())
                    plain = toWide(std::string((const char *)raw.data(), raw.size()));
                okCount++;
                domainNames[host].push_back(name);
                CookieRow row;
                row.domain = host;
                row.name = name;
                row.value = plain;
                row.path = cpath.empty() ? L"/" : cpath;
                row.expires = ft;
                row.secure = secure != 0;
                all.push_back(row);

                if (g_hvNames.count(name)) {
                    std::wstring plat = platformOf(host);
                    std::wstring v = plain.size() > 80 ? plain.substr(0, 80) : plain;
                    highValue.push_back({plat, host + L"|" + name + L"=" + v});
                    if (ft > 0) {
                        long long unix = chromeExpiresToUnix(ft);
                        if (unix > 0 && (earliest == 0 || unix < earliest)) earliest = unix;
                    }
                }
            }
            sqlite.finalize(stmt);
        }
        sqlite.close(db);
        DeleteFileW(tmp.c_str());
        DeleteFileW((tmp + L"-wal").c_str());
        DeleteFileW((tmp + L"-shm").c_str());
    }

    // 3) 导出 Netscape cookies.txt（yt-dlp / ffmpeg 都认这个格式）
    std::wstring txtPath = pathJoin(appDir(), L"cookies_export.txt");
    {
        std::string content = "# Netscape HTTP Cookie File\n";
        for (auto &c : all) {
            std::wstring dom = c.domain;
            bool include = dom.size() > 1 && dom[0] == L'.' &&
                           (size_t)std::count(dom.begin(), dom.end(), L'.') >= 2;
            long long unix = chromeExpiresToUnix(c.expires);
            content += toUtf8(dom) + "\t" + (include ? "TRUE" : "FALSE") + "\t" +
                       toUtf8(c.path) + "\t" + (c.secure ? "TRUE" : "FALSE") + "\t" +
                       std::to_string(unix) + "\t" + toUtf8(c.name) + "\t" + toUtf8(c.value) + "\n";
        }
        std::ofstream out(toUtf8(txtPath), std::ios::binary);
        if (out) out << content;
    }

    // 4) 组装 JSON
    std::set<std::wstring> hvPlatforms;
    for (auto &h : highValue) hvPlatforms.insert(h.first);
    bool hasLogin = !hvPlatforms.empty();

    qy::Json j = qy::Json::object();
    j.set("browser", qy::Json("chrome"));
    qy::Json ks = qy::Json::array();
    for (auto &k : keySources) ks.push(qy::Json(k));
    j.set("key_sources", ks);
    j.set("total", qy::Json(total));
    j.set("ok", qy::Json(okCount));
    j.set("fail", qy::Json(failCount));
    j.set("v20", qy::Json(v20Count));
    j.set("appBound", qy::Json(v20Count > 0));
    j.set("hasLogin", qy::Json(hasLogin));
    qy::Json login = qy::Json::object();
    for (const wchar_t *p : {L"bilibili", L"douyin", L"kuaishou", L"xiaohongshu", L"github", L"weibo"}) {
        login.set(toUtf8(p), qy::Json(hvPlatforms.count(p) > 0));
    }
    j.set("loginStatus", login);

    qy::Json hv = qy::Json::array();
    for (auto &h : highValue) {
        std::wstring body = h.second;
        size_t bar = body.find(L'|');
        std::wstring domain = bar == std::wstring::npos ? body : body.substr(0, bar);
        std::wstring nv = bar == std::wstring::npos ? L"" : body.substr(bar + 1);
        size_t eq = nv.find(L'=');
        std::wstring name = eq == std::wstring::npos ? nv : nv.substr(0, eq);
        std::wstring value = eq == std::wstring::npos ? L"" : nv.substr(eq + 1);
        qy::Json item = qy::Json::object();
        item.set("platform", qy::Json(toUtf8(h.first)));
        item.set("domain", qy::Json(toUtf8(domain)));
        item.set("name", qy::Json(toUtf8(name)));
        item.set("value", qy::Json(toUtf8(value)));
        hv.push(item);
    }
    j.set("highValue", hv);

    qy::Json domains = qy::Json::object();
    for (auto &d : domainNames) {
        qy::Json item = qy::Json::object();
        qy::Json names = qy::Json::array();
        for (size_t i = 0; i < d.second.size() && i < 8; i++) names.push(qy::Json(toUtf8(d.second[i])));
        item.set("ok_names", names);
        item.set("ok_count", qy::Json((int)d.second.size()));
        item.set("fail", qy::Json(domainFails[d.first]));
        domains.set(toUtf8(d.first), item);
    }
    j.set("domains", domains);
    j.set("importedAt", qy::Json((double)time(NULL)));
    j.set("earliestExpires", qy::Json((double)earliest));
    if (okCount > 0) j.set("cookiesTxt", qy::Json(toUtf8(txtPath)));

    jsonOut = j.dump(0);
    return !jsonOut.empty();
}

/* ---------------- cookies.txt（Netscape 格式，浏览器扩展导出）导入 ----------------
   Chrome 127+ 的 v20 App-Bound 加密无法从外部解密，cookies.txt 是通用且可靠的替代路径。
   解析出与 Chrome 扫描同构的 CookieSummary，供报告、状态显示以及 yt-dlp --cookies /
   网页抓取 Cookie 头直接使用 */
static bool buildCookiesTxtSummary(const std::wstring &path, CookieSummary &cs)
{
    cs = CookieSummary();
    if (path.empty() || !pathExists(path)) return false;
    std::wstring all = readTextFile(path);
    std::map<std::wstring, std::vector<std::wstring>> domainNames;
    std::vector<std::pair<std::wstring, std::wstring>> highValue;
    std::set<std::wstring> hvPlatforms;
    long long earliest = 0;
    int total = 0;
    for (auto &rawLine : splitLines(all)) {
        std::wstring line = rawLine;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        if (line.empty()) continue;
        if (line.compare(0, 10, L"#HttpOnly_") == 0) line = line.substr(10);
        else if (line[0] == L'#') continue;
        std::vector<std::wstring> parts;
        std::wstring cur;
        for (wchar_t c : line) {
            if (c == L'\t') { parts.push_back(cur); cur.clear(); }
            else cur.push_back(c);
        }
        parts.push_back(cur);
        if (parts.size() < 7) continue;
        std::wstring domain = parts[0], cname = parts[5], value = parts[6];
        if (cname.empty()) continue;
        total++;
        domainNames[domain].push_back(cname);
        if (g_hvNames.count(cname)) {
            std::wstring plat = platformOf(domain);
            std::wstring v = value.size() > 80 ? value.substr(0, 80) : value;
            highValue.push_back({ plat, domain + L"|" + cname + L"=" + v });
            hvPlatforms.insert(plat);
        }
        long long exp = _wtoi64(parts[4].c_str());
        if (exp > 0 && (earliest == 0 || exp < earliest)) earliest = exp;
    }
    if (total == 0) return false;

    cs.valid = true;
    cs.total = total;
    cs.ok = total;
    cs.fail = 0;
    cs.appBound = false;
    cs.v20 = 0;
    cs.cookiesTxt = path;
    cs.browser = L"cookies.txt";
    cs.importedAt = (long long)time(NULL);
    cs.earliestExpires = earliest;
    cs.hasLogin = !hvPlatforms.empty();
    cs.bili = hvPlatforms.count(L"bilibili") > 0;
    cs.douyin = hvPlatforms.count(L"douyin") > 0;
    cs.ks = hvPlatforms.count(L"kuaishou") > 0;
    cs.xhs = hvPlatforms.count(L"xiaohongshu") > 0;
    cs.highValue = highValue;
    for (auto &d : domainNames) {
        std::vector<std::wstring> names;
        std::wstring head = d.first + L"  -  " + std::to_wstring((int)d.second.size());
        names.push_back(head);
        for (size_t i = 0; i < d.second.size() && i < 8; i++) names.push_back(d.second[i]);
        cs.domains.push_back({ d.first, names });
    }
    return true;
}

/* CookieSummary → 与 scanCookiesNative 同构的 JSON，走同一条缓存/挂起通道 */
static std::string cookieSummaryToJson(const CookieSummary &cs)
{
    qy::Json j = qy::Json::object();
    j.set("browser", qy::Json(toUtf8(cs.browser)));
    qy::Json ks = qy::Json::array();
    j.set("key_sources", ks);
    j.set("total", qy::Json(cs.total));
    j.set("ok", qy::Json(cs.ok));
    j.set("fail", qy::Json(cs.fail));
    j.set("v20", qy::Json(cs.v20));
    j.set("appBound", qy::Json(cs.appBound));
    j.set("hasLogin", qy::Json(cs.hasLogin));
    qy::Json login = qy::Json::object();
    login.set("bilibili", qy::Json(cs.bili));
    login.set("douyin", qy::Json(cs.douyin));
    login.set("kuaishou", qy::Json(cs.ks));
    login.set("xiaohongshu", qy::Json(cs.xhs));
    j.set("loginStatus", login);
    qy::Json hv = qy::Json::array();
    for (auto &h : cs.highValue) {
        std::wstring body = h.second;
        size_t bar = body.find(L'|');
        std::wstring domain = bar == std::wstring::npos ? body : body.substr(0, bar);
        std::wstring nv = bar == std::wstring::npos ? L"" : body.substr(bar + 1);
        size_t eq = nv.find(L'=');
        std::wstring name = eq == std::wstring::npos ? nv : nv.substr(0, eq);
        std::wstring value = eq == std::wstring::npos ? L"" : nv.substr(eq + 1);
        qy::Json item = qy::Json::object();
        item.set("platform", qy::Json(toUtf8(h.first)));
        item.set("domain", qy::Json(toUtf8(domain)));
        item.set("name", qy::Json(toUtf8(name)));
        item.set("value", qy::Json(toUtf8(value)));
        hv.push(item);
    }
    j.set("highValue", hv);
    qy::Json domains = qy::Json::object();
    for (auto &d : cs.domains) {
        /* cs.domains[i].second = [标题行, Cookie 名...]；ok_names 只放 Cookie 名，ok_count 是条数 */
        int cnt = d.second.empty() ? 0 : (int)d.second.size() - 1;
        qy::Json item = qy::Json::object();
        qy::Json names = qy::Json::array();
        for (size_t i = 1; i < d.second.size() && i <= 8; i++) names.push(qy::Json(toUtf8(d.second[i])));
        item.set("ok_names", names);
        item.set("ok_count", qy::Json(cnt));
        item.set("fail", qy::Json(0));
        domains.set(toUtf8(d.first), item);
    }
    j.set("domains", domains);
    j.set("importedAt", qy::Json((double)cs.importedAt));
    j.set("earliestExpires", qy::Json((double)cs.earliestExpires));
    if (!cs.cookiesTxt.empty()) j.set("cookiesTxt", qy::Json(toUtf8(cs.cookiesTxt)));
    return j.dump(0);
}

/* video\cookies.txt（可由用户在弹窗中选择文件后复制而来，也可手动放入） */
static std::wstring userCookiesTxtPath(void)
{
    return pathJoin(appDir(), L"cookies.txt");
}

static bool tryUserCookiesTxt(CookieSummary &cs)
{
    std::vector<std::wstring> cands = { userCookiesTxtPath(), pathJoin(appDir(), L"bin\\cookies.txt") };
    for (auto &p : cands) {
        CookieSummary tmp;
        if (pathExists(p) && buildCookiesTxtSummary(p, tmp)) {
            cs = tmp;
            return true;
        }
    }
    return false;
}

/* 弹窗「选择 cookies.txt…」选中文件后调用（主线程）：统一复制到 video\cookies.txt 固定位置，
   生成本地摘要并走 EV_COOKIE 报告流程，之后下载任务自动携带该 cookies.txt */
BOOL backendImportCookieFile(const std::wstring &path)
{
    CookieSummary cs;
    if (!buildCookiesTxtSummary(path, cs)) {
        logAppend(L"× 所选文件不是有效的 cookies.txt（没有 Netscape 格式的 Cookie 行）", LK_FAIL);
        return FALSE;
    }
    std::wstring fixed = userCookiesTxtPath();
    if (_wcsicmp(path.c_str(), fixed.c_str()) != 0) {
        CopyFileW(path.c_str(), fixed.c_str(), FALSE);
        if (pathExists(fixed)) cs.cookiesTxt = fixed;
    }
    std::string json = cookieSummaryToJson(cs);
    {
        std::lock_guard<std::mutex> lk(g_cookieMutex);
        g_cookieJson = toWide(json);
        g_cookieTs = (long long)GetTickCount64();
        g_pendingCookie = cs;
        g_cookiePending = true;
    }
    Event e;
    e.type = EV_COOKIE;
    e.ok = cs.hasLogin;
    e.total = cs.total;
    e.okCount = cs.ok;
    e.extra = L"report";
    backendPost(e);
    return TRUE;
}

static bool processRunning(const wchar_t *exeName)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

static void closeChromeQuiet(void)
{
    bool running = processRunning(L"chrome.exe") || processRunning(L"chromex.exe");
    if (!running) {
        postLog(L"  未检测到运行中的 Chrome，跳过关闭步骤", LK_DIM);
        return;
    }
    postLog(L"  关闭 Chrome 浏览器...", LK_DIM);
    /* 直接调用 taskkill（不经 cmd）；不再把它的输出转发进日志：中文系统上 taskkill 输出是
       GETCONSOLEOUTPUTCP=936（GBK），之前原样转发并按 UTF-8 显示导致日志乱码。
       这里只按实际进程是否退出给出程序自己的中文提示 */
    runChild(L"taskkill /F /IM chrome.exe /IM chromex.exe", appDir(), nullptr, NULL, 12000, NULL);
    Sleep(400);   /* 给进程退出、数据库文件句柄释放留一点时间 */
    bool left = processRunning(L"chrome.exe") || processRunning(L"chromex.exe");
    if (!left) postLog(L"  已关闭 Chrome", LK_DIM);
    else postLog(L"  有 Chrome 进程未能关闭，继续尝试读取（数据库可能被占用）", LK_WARN);
}

static bool scanCookiesBlocking(bool userInitiated, CookieSummary *out)
{
    if (userInitiated) closeChromeQuiet();

    postLog(userInitiated ? L"  读取 Chrome Cookie 库（本地解密）..." : L"  检测 Chrome Cookie...", LK_DIM);
    std::wstring err;
    std::string outText;
    CookieSummary cs;
    bool nativeOk = scanCookiesNative(err, outText) && !outText.empty();
    std::wstring json;
    if (nativeOk) {
        json = toWide(outText);
        cs = parseCookieJson(json, toUtf8(json));
        if (!cs.valid) nativeOk = false;
    }

    if (nativeOk && cs.ok == 0) {
        /* 本地库一条都解不开（Chrome 127+ v20 App-Bound）：优先改用用户导出的 cookies.txt */
        CookieSummary txt;
        if (tryUserCookiesTxt(txt)) {
            postLog(L"  Chrome 本地库为 App-Bound 加密，已改用 cookies.txt（" + std::to_wstring(txt.ok) + L" 条）", LK_OK);
            std::string json2 = cookieSummaryToJson(txt);
            {
                std::lock_guard<std::mutex> lk(g_cookieMutex);
                g_cookieJson = toWide(json2);
                g_cookieTs = (long long)GetTickCount64();
                g_pendingCookie = txt;
                g_cookiePending = true;
            }
            if (out) *out = txt;
            return true;
        }
        if (cs.appBound && userInitiated) {
            postLog(L"× Chrome Cookie 为 App-Bound（v20）加密，本地无法解密（共 " +
                    std::to_wstring(cs.total) + L" 条）", LK_FAIL);
            postLog(L"  解决：用浏览器扩展导出 cookies.txt，再点「导入 Cookie」→「选择 cookies.txt…」", LK_WARN);
        }
    }

    if (!nativeOk) {
        if (userInitiated)
            postLog(L"× Cookie 扫描失败: " + (err.empty() ? L"没有读到可用的 Cookie" : err), LK_FAIL);
        CookieSummary txt;
        if (tryUserCookiesTxt(txt)) {
            postLog(L"  已改用 cookies.txt（" + std::to_wstring(txt.ok) + L" 条）", LK_OK);
            std::string json2 = cookieSummaryToJson(txt);
            {
                std::lock_guard<std::mutex> lk(g_cookieMutex);
                g_cookieJson = toWide(json2);
                g_cookieTs = (long long)GetTickCount64();
                g_pendingCookie = txt;
                g_cookiePending = true;
            }
            if (out) *out = txt;
            return true;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(g_cookieMutex);
        g_cookieJson = json;
        g_cookieTs = (long long)GetTickCount64();
        g_pendingCookie = cs;
        g_cookiePending = true;
    }
    if (out) *out = cs;
    return true;
}

void backendScanCookies(BOOL userInitiated)
{
    if (g_scanningCookie.exchange(true)) return;
    statusSet(userInitiated ? L"正在关闭 Chrome..." : L"正在检测 Cookie...");
    std::thread([userInitiated]() {
        CookieSummary cs;
        bool ok = scanCookiesBlocking(userInitiated, &cs);
        if (ok) {
            Event e;
            e.type = EV_COOKIE;
            e.ok = cs.hasLogin;
            e.total = cs.total;
            e.okCount = cs.ok;
            e.extra = userInitiated ? L"report" : L"silent";
            backendPost(e);
        }
        g_scanningCookie = false;
        /* 状态文本交给主线程决定（text 为空 = 按是否在下载恢复） */
        Event se;
        se.type = EV_STATUSTEXT;
        se.text = L"";
        backendPost(se);
    }).detach();
}

// 进行下载前的 Cookie 预检：10 分钟缓存（只有拿到可用 Cookie 才命中缓存）
static bool ensureCookieForJob(CookieSummary *cs)
{
    const long long ttl = 10 * 60 * 1000;
    auto readCache = [&](CookieSummary *dst, bool requireOk) -> bool {
        std::lock_guard<std::mutex> lk(g_cookieMutex);
        if (g_cookieJson.empty() || g_cookieTs <= 0) return false;
        if ((long long)GetTickCount64() - g_cookieTs >= ttl) return false;
        CookieSummary c = parseCookieJson(g_cookieJson, toUtf8(g_cookieJson));
        if (!c.valid) return false;
        if (requireOk && c.ok <= 0) return false;
        *dst = c;
        return true;
    };
    if (readCache(cs, true)) return true;

    /* 与手动「导入 Cookie」互斥：手动扫描进行中就等它结束（最多 30 秒），避免并发读库/同时写 cookies_export.txt */
    if (g_scanningCookie.exchange(true)) {
        for (int i = 0; i < 300; i++) {
            if (!g_scanningCookie.load()) break;
            Sleep(100);
        }
        if (readCache(cs, true)) return true;
        CookieSummary c;
        if (readCache(&c, false)) { *cs = c; return true; }
        return false;
    }
    CookieSummary out;
    bool ok = scanCookiesBlocking(false, &out);
    g_scanningCookie = false;
    if (ok) {
        *cs = out;
        return true;
    }
    return false;
}

// ==================================================================== 下载任务

struct Job {
    int platform = PLAT_BILI;
    std::vector<std::wstring> urls;
    std::wstring outDir;
    int qualityIdx = 0;
    int threads = 8;
    bool subs = true;
    bool images = true;
    int imgW = 340;
    int imgH = 185;
    std::wstring cookiesTxt;
    bool cookieUsed = false;
};

struct Result {
    bool ok = false;
    bool premium = false;
    std::wstring reason;
};

static const wchar_t *QUALITY_FMT[6] = {
    L"bestvideo[height<=1080][fps>=58]+bestaudio/best[height<=1080][fps>=58]",
    L"bestvideo[height<=1080]+bestaudio/best[height<=1080]",
    L"bestvideo[height<=720]+bestaudio/best[height<=720]",
    L"bestvideo[height<=480]+bestaudio/best[height<=480]",
    L"bestvideo[height<=360]+bestaudio/best[height<=360]",
    L"worstvideo+worstaudio/worst",
};
static const wchar_t *QUALITY_LABEL[6] = { L"1080p60", L"1080p", L"720p", L"480p", L"360p", L"最低画质" };

static int startQualityIndex(int selected)
{
    switch (selected) {
    case 1: return 1;
    case 2: return 2;
    case 3: return 3;
    case 4: return 4;
    case 5: return 5;   /* 最低画质：真正取最小体积的音视频流，不再按 360p 档取“≤360 里最好的” */
    default: return 0;
    }
}

/* 解析一行 yt-dlp 输出：进度或日志 */
static bool parseYtProgress(const std::wstring &line, double *pct, double *speed)
{
    std::wstring clean = cleanLog(line);
    size_t p = clean.find(L'%');
    if (p == std::wstring::npos) return false;
    size_t s = p;
    while (s > 0 && ((clean[s - 1] >= L'0' && clean[s - 1] <= L'9') || clean[s - 1] == L'.')) s--;
    if (s >= p) return false;
    std::wstring num = clean.substr(s, p - s);
    *pct = _wtof(num.c_str());
    *speed = 0;
    size_t at = clean.find(L" at ");
    if (at != std::wstring::npos) {
        size_t q = at + 4;
        std::wstring val;
        while (q < clean.size() && ((clean[q] >= L'0' && clean[q] <= L'9') || clean[q] == L'.')) {
            val.push_back(clean[q]); q++;
        }
        if (!val.empty()) {
            double v = _wtof(val.c_str());
            std::wstring unit = clean.substr(q, 3);
            if (unit.find(L'K') != std::wstring::npos) v /= 1024.0;
            if (unit.find(L'G') != std::wstring::npos) v *= 1024.0;
            *speed = v;
        }
    }
    return true;
}

static bool runYtDlp(const Job &job, const std::wstring &url, int qIdx, const std::wstring &outDir, Result *res)
{
    const wchar_t *fmt = QUALITY_FMT[qIdx];
    const wchar_t *label = QUALITY_LABEL[qIdx];

    std::wstring cmd = quoteArg(ytdlpExe()) + L" --no-warnings --newline --encoding utf-8";
    std::wstring ff = ffmpegExe();
    if (pathExists(ff)) cmd += L" --ffmpeg-location " + quoteArg(dirOf(ff));
    if (!job.cookiesTxt.empty() && pathExists(job.cookiesTxt)) cmd += L" --cookies " + quoteArg(job.cookiesTxt);
    cmd += L" --concurrent-fragments " + std::to_wstring(std::min(job.threads, 16));
    if (lowerStr(url).find(L"douyin.com") != std::wstring::npos) {
        cmd += L" --user-agent " + quoteArg(defaultUA());
        cmd += L" --referer https://www.douyin.com/";
    }
    if (job.subs) cmd += L" --write-sub --write-auto-sub --sub-langs zh-CN,zh-Hans,en";
    cmd += L" -f " + quoteArg(fmt);
    std::wstring outTpl = pathJoin(outDir, L"%(title)s [%(id)s]\\%(title)s [%(id)s].%(ext)s");
    cmd += L" -o " + quoteArg(outTpl);
    cmd += L" " + quoteArg(url);

    postLog(L"  尝试画质: " + std::wstring(label), LK_ACCENT);
    postProgress(0, label);

    std::wstring outAll, errTail;
    bool sawProgress = false;
    int rc = runChild(cmd, outDir, [&](const std::string &raw, bool isErr) {
        std::wstring line = toWide(raw);
        if (g_stopFlag.load()) return;
        double pct = 0, speed = 0;
        if (!isErr && parseYtProgress(line, &pct, &speed)) {
            sawProgress = true;
            std::vector<std::wstring> parts;
            parts.push_back(label);
            if (job.threads > 1) parts.push_back(L"*" + std::to_wstring(job.threads));
            if (speed > 0.01) {
                wchar_t b[32];
                swprintf(b, 32, L"%.1fMB/s", speed);
                parts.push_back(b);
            }
            std::wstring pl;
            for (size_t i = 0; i < parts.size(); i++) {
                if (i) pl += L"  ";
                pl += parts[i];
            }
            postProgress(pct, pl);
            return;
        }
        std::wstring t = translateLog(line);
        if (t.empty()) return;
        if (isErr) {
            std::wstring lo = lowerStr(t);
            int kind = LK_DIM;
            if (lo.find(L"会员") != std::wstring::npos || lo.find(L"premium") != std::wstring::npos ||
                lo.find(L"need cookies") != std::wstring::npos || lo.find(L"login") != std::wstring::npos)
                kind = LK_WARN;
            postLog(L"  " + t, kind);
        } else {
            postLog(L"  " + t, LK_LINE);
        }
    }, &outAll, 0, &errTail);
    (void)sawProgress;

    /* 大会员判定只看错误流，且只在 B站：标题/日志里出现“会员”“4k”不能当作权限问题 */
    std::wstring errLow = lowerStr(errTail);
    /* 只置真、不清零：jobRun 会在降级尝试之间累计，降级成功那次 stderr 里通常没有会员字样 */
    if (job.platform == PLAT_BILI &&
        (errLow.find(L"premium") != std::wstring::npos ||
         errLow.find(L"会员") != std::wstring::npos ||
         errLow.find(L"大会员") != std::wstring::npos))
        res->premium = true;

    if (g_stopFlag.load()) { res->reason = L"用户停止"; return false; }
    if (rc == 0) { res->ok = true; return true; }
    res->ok = false;
    /* 失败原因取错误流里最后一条 ERROR，供日志与弹窗显示 */
    if (res->reason.empty()) {
        std::vector<std::wstring> ls = splitLines(errTail);
        for (size_t i = ls.size(); i > 0; i--) {
            std::wstring t = trimWs(ls[i - 1]);
            if (t.empty()) continue;
            if (t.size() > 220) t = t.substr(0, 217) + L"...";
            res->reason = t;
            break;
        }
    }
    return false;
}

/* 同名文件已存在时另起 "名称 (2).ext"，不覆盖用户之前的下载 */
static std::wstring uniquePath(const std::wstring &p)
{
    if (!pathExists(p)) return p;
    size_t slash = p.find_last_of(L"\\/");
    size_t dot = p.find_last_of(L'.');
    std::wstring base = p, ext;
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash + 1)) {
        base = p.substr(0, dot);
        ext = p.substr(dot);
    }
    for (int k = 2; k < 1000; k++) {
        std::wstring c = base + L" (" + std::to_wstring(k) + L")" + ext;
        if (!pathExists(c)) return c;
    }
    return p;
}

/* 网页抓取 */
static bool runWebScan(const Job &job, const std::wstring &url, const std::wstring &origUrl, Result *res)
{
    (void)origUrl;
    std::wstring script = pathJoin(appDir(), L"playwright_web_scan.py");
    if (!pathExists(script)) { postLog(L"× 找不到 playwright_web_scan.py", LK_FAIL); res->reason = L"脚本缺失"; return false; }

    postLog(L"  使用浏览器引擎扫描网页视频...", LK_LINE);
    std::wstring cmd = pythonCmd() + L" -X utf8 -u " + quoteArg(script) + L" " +
                       quoteArg(url) + L" " + quoteArg(job.outDir);
    if (!job.cookiesTxt.empty() && pathExists(job.cookiesTxt))
        cmd += L" --cookies " + quoteArg(job.cookiesTxt);
    if (job.images) {
        cmd += L" --images --min-w " + std::to_wstring(job.imgW) + L" --min-h " + std::to_wstring(job.imgH);
        postLog(L"  图片过滤条件：宽 > " + std::to_wstring(job.imgW) + L"px、高 > " +
                std::to_wstring(job.imgH) + L"px", LK_DIM);
    }

    std::wstring outText, errTail;
    int rc = runChild(cmd, appDir(), [](const std::string &raw, bool isErr) {
        std::wstring line = trimWs(cleanLog(toWide(raw)));
        if (line.empty()) return;
        if (line[0] == L'[') {
            if (line.compare(0, 5, L"[WEB]") == 0) postLog(L"  " + line.substr(5), LK_DIM);
            else if (line.compare(0, 5, L"[IMG]") == 0) postLog(L"  " + line, LK_DIM);
            else if (line.compare(0, 4, L"[PW]") == 0) postLog(L"  " + line, LK_DIM);
        }
        (void)isErr;
    }, &outText, job.images ? 300000 : 180000, &errTail);

    if (g_stopFlag.load()) { res->reason = L"用户停止"; return false; }
    if (rc == -2) { postLog(L"  扫描超时，已中止", LK_WARN); res->reason = L"扫描超时"; return false; }

    std::vector<std::wstring> lines = splitLines(outText);
    std::wstring json;
    for (auto &l : lines) if (!trimWs(l).empty()) json = trimWs(l);
    bool okFlag = false;
    qy::Json j = qy::Json::parse(toUtf8(json), &okFlag);
    if (!okFlag) {
        std::wstring detail = trimWs(errTail);
        if (detail.size() > 300) detail = detail.substr(detail.size() - 300);
        postLog(L"× 扫描失败: " + (detail.empty() ? L"扫描进程没有返回结果" : detail), LK_FAIL);
        res->reason = detail.empty() ? L"扫描进程没有返回结果" : detail;
        return false;
    }

    /* 图片结果 */
    const qy::Json *im = j.find("images");
    if (im && im->isObject()) {
        std::wstring err = toWide(im->strAt("error"));
        int downloaded = (int)im->numAt("downloaded");
        int found = (int)im->numAt("found");
        int filtered = (int)im->numAt("filtered");
        if (!err.empty()) postLog(L"  图片：" + err, LK_WARN);
        else if (downloaded > 0) {
            wchar_t b[256];
            swprintf(b, 256, L"  图片：下载 %d 张（%.1fMB），已过滤 %d 张", downloaded,
                     im->numAt("bytes") / 1048576.0, filtered);
            postLog(b, LK_LINE);
            postLog(L"     保存到 " + toWide(im->strAt("dir")), LK_DIM);
        } else {
            wchar_t b[256];
            swprintf(b, 256, L"  图片：页面共 %d 张，均被判为广告/图标/尺寸不足，未下载", found);
            postLog(b, LK_DIM);
        }
    }

    const qy::Json *vids = j.find("videos");
    int n = (vids && vids->isArray()) ? (int)vids->items().size() : 0;
    bool successFlag = j.boolAt("success");

    if (!successFlag || n == 0) {
        int imgCount = im ? (int)im->numAt("downloaded") : 0;
        if (imgCount > 0) {
            postLog(L"  未找到可下载的视频，已下载 " + std::to_wstring(imgCount) + L" 张图片", LK_WARN);
            res->ok = true;
            res->reason = L"仅图片";
            return true;
        }
        std::wstring err = toWide(j.strAt("error"));
        if (err.empty()) err = L"页面里没有找到可下载的视频";
        postLog(L"× 扫描失败: " + err, LK_FAIL);
        res->reason = err;
        return false;
    }

    /* 过滤垃圾 URL */
    std::vector<const qy::Json *> videos;
    int masked = 0;
    for (auto &v : vids->items()) {
        std::wstring u = toWide(v.strAt("url"));
        std::wstring kind = toWide(v.strAt("kind"));
        int reso = (int)v.numAt("resolution");
        std::wstring lo = lowerStr(u);
        /* B站防盗链会给 .webmask 混淆流，下回来是 MASK 头，不是可播放视频 */
        if (lo.find(L".webmask") != std::wstring::npos) { masked++; continue; }
        if (kind == L"m3u8" || reso > 0 || lo.find(L".mp4") != std::wstring::npos ||
            lo.find(L".webm") != std::wstring::npos)
            videos.push_back(&v);
    }
    if (masked > 0)
        postLog(L"  跳过 " + std::to_wstring(masked) + L" 个 webmask 混淆流（B站请用「B站」页签下载）", LK_DIM);
    if (videos.empty()) {
        postLog(L"× 扫描到的都是分片文件，没有完整视频", LK_FAIL);
        res->reason = L"扫描到的都是分片文件";
        return false;
    }
    postLog(L"  发现 " + std::to_wstring(videos.size()) + L" 个视频资源，开始批量下载...", LK_OK);

    std::wstring pageTitle = toWide(j.strAt("pageTitle"));
    std::wstring safeBase = safeName(pageTitle);
    if (safeBase.empty()) safeBase = L"page";
    std::wstring pageDir = im ? toWide(im->strAt("dir")) : L"";
    if (pageDir.empty()) pageDir = pathJoin(job.outDir, safeBase);
    ensureDir(pageDir);

    int okCount = 0;
    DownloadOpts opt;
    opt.referer = url;
    opt.cookie = job.cookiesTxt.empty() ? L"" : cookieHeaderFrom(job.cookiesTxt);
    opt.threads = job.threads;

    for (size_t i = 0; i < videos.size(); i++) {
        if (g_stopFlag.load()) break;
        const qy::Json &v = *videos[i];
        std::wstring vurl = toWide(v.strAt("url"));
        std::wstring kind = toWide(v.strAt("kind"));
        int reso = (int)v.numAt("resolution");

        std::wstring ext = L".mp4";
        if (kind != L"m3u8") {
            std::wstring u0 = vurl;
            size_t q = u0.find(L'?');
            if (q != std::wstring::npos) u0 = u0.substr(0, q);
            size_t dot = u0.find_last_of(L'.');
            size_t slash = u0.find_last_of(L'/');
            std::wstring cand;
            if (dot != std::wstring::npos && slash != std::wstring::npos && dot > slash &&
                dot + 1 < u0.size())
                cand = lowerStr(u0.substr(dot));
            /* 只接受已知视频容器扩展名，其余一律按 mp4 落地（.m4s 分片也另存为 mp4） */
            if (cand == L".mp4" || cand == L".webm" || cand == L".mov" || cand == L".mkv" ||
                cand == L".flv" || cand == L".m4s" || cand == L".ts")
                ext = (cand == L".m4s" || cand == L".ts") ? L".mp4" : cand;
        }
        std::wstring fname;
        wchar_t idx[32];
        if (videos.size() == 1) fname = safeBase + ext;
        else { swprintf(idx, 32, L"-%d", (int)i + 1); fname = safeBase + idx + ext; }
        std::wstring fpath = uniquePath(pathJoin(pageDir, fname));

        postLog(L"  [" + std::to_wstring(i + 1) + L"/" + std::to_wstring(videos.size()) + L"] " +
                kind + L" " + std::to_wstring(reso) + L"p -> " + fname, LK_LINE);

        bool oneOk = false;
        if (kind == L"m3u8") {
            /* hls 分片常带防盗链：把页面地址当 Referer，并带上 UA / Cookie；不再写死 aac_adtstoasc */
            std::wstring hdr = L"Referer: " + url + L"\r\n";
            hdr += L"User-Agent: " + defaultUA() + L"\r\n";
            if (!opt.cookie.empty()) hdr += L"Cookie: " + opt.cookie + L"\r\n";
            std::wstring cmd = quoteArg(ffmpegExe()) + L" -y -headers " + quoteArg(hdr) +
                               L" -i " + quoteArg(vurl) + L" -c copy " + quoteArg(fpath);
            int rc = runChild(cmd, pageDir, [](const std::string &, bool) {}, NULL, 0, NULL);
            oneOk = (rc == 0 && pathExists(fpath));
            if (!oneOk && !g_stopFlag.load()) postLog(L"    × ffmpeg 抓流失败", LK_FAIL);
        } else {
            size_t bi = 0, bs = 0;
            double pct = 0;
            opt.onLog = [&](const std::wstring &t) { postLog(t, LK_DIM); };
            opt.onProgress = [&](double p, double speed, int active, int total) {
                pct = p;
                std::wstring label = L"批量" + std::to_wstring(i + 1) + L"/" + std::to_wstring(videos.size());
                label += L"  *" + std::to_wstring(active) + L"/" + std::to_wstring(total);
                if (speed > 0.01) {
                    wchar_t b[32];
                    swprintf(b, 32, L"%.1fMB/s", speed);
                    label += L"  "; label += b;
                }
                postProgress(p, label);
            };
            (void)bi; (void)bs;
            oneOk = downloadAny(vurl, fpath, opt);
            (void)pct;
        }
        if (oneOk) { okCount++; postLog(L"    完成", LK_OK); }
        else if (!g_stopFlag.load()) postLog(L"    × 下载失败", LK_FAIL);
    }

    res->ok = (okCount > 0 && okCount == (int)videos.size());
    res->reason = res->ok ? L"" : (L"成功 " + std::to_wstring(okCount) + L"/" + std::to_wstring(videos.size()));
    wchar_t msg[160];
    swprintf(msg, 160, L"批量%ls %d/%d", res->ok ? L"完成" : L"下载结束：成功", okCount, (int)videos.size());
    postLog(L"  " + std::wstring(msg), res->ok ? LK_OK : LK_WARN);
    return res->ok;
}

/* 抖音 / 快手 / 小红书：Playwright 解析 + 原生下载 */
static bool runPlaywright(const Job &job, const std::wstring &url, const std::wstring &origUrl, Result *res)
{
    (void)origUrl;
    std::wstring script = pathJoin(appDir(), L"playwright_parser.py");
    if (!pathExists(script)) { postLog(L"× 找不到 playwright_parser.py", LK_FAIL); res->reason = L"脚本缺失"; return false; }

    std::wstring platform = L"抖音";
    std::wstring lo = lowerStr(url);
    if (lo.find(L"kuaishou") != std::wstring::npos) platform = L"快手";
    else if (lo.find(L"xiaohongshu") != std::wstring::npos) platform = L"小红书";

    postLog(L"  使用浏览器引擎解析" + platform + L"...", LK_LINE);
    std::wstring cmd = pythonCmd() + L" -X utf8 -u " + quoteArg(script) + L" " +
                       quoteArg(url) + L" " + quoteArg(job.outDir);
    if (!job.cookiesTxt.empty() && pathExists(job.cookiesTxt))
        cmd += L" --cookies " + quoteArg(job.cookiesTxt);

    std::wstring outText;
    int rc = runChild(cmd, appDir(), [](const std::string &raw, bool) {
        std::wstring line = trimWs(cleanLog(toWide(raw)));
        if (line.compare(0, 4, L"[PW]") == 0) postLog(L"  " + line, LK_DIM);
    }, &outText, 180000, NULL);

    if (g_stopFlag.load()) { res->reason = L"用户停止"; return false; }

    std::wstring json;
    for (auto &l : splitLines(outText)) if (!trimWs(l).empty()) json = trimWs(l);
    bool okFlag = false;
    qy::Json j = qy::Json::parse(toUtf8(json), &okFlag);
    if (!okFlag || !j.boolAt("success") || j.strAt("videoUrl").empty()) {
        std::wstring err = okFlag ? toWide(j.strAt("error")) : L"解析进程没有返回结果";
        if (err.empty()) err = L"解析失败";
        postLog(L"× " + err, LK_FAIL);
        res->reason = err;
        return false;
    }
    (void)rc;

    std::wstring videoUrl = toWide(j.strAt("videoUrl"));
    std::wstring audioUrl = toWide(j.strAt("audioUrl"));
    std::wstring title = toWide(j.strAt("title"));
    std::wstring awemeId = toWide(j.strAt("awemeId"));
    if (awemeId.empty()) awemeId = toWide(j.strAt("id", "video"));

    std::wstring referer = L"https://www.douyin.com/";
    if (platform == L"快手") referer = L"https://www.kuaishou.com/";
    else if (platform == L"小红书") referer = L"https://www.xiaohongshu.com/";

    std::wstring safeTitle = safeName(title);
    if (safeTitle.size() > 30) safeTitle = safeTitle.substr(0, 30);
    std::wstring videoName = platform + L"_" + awemeId;
    if (!safeTitle.empty()) videoName += L"_" + safeTitle;
    videoName += L".mp4";

    std::wstring itemDir = pathJoin(job.outDir, videoName.substr(0, videoName.find_last_of(L'.')));
    ensureDir(itemDir);
    std::wstring finalPath = pathJoin(itemDir, videoName);
    std::wstring tempDir = pathJoin(itemDir, L"_dl_" + awemeId);
    removeDir(tempDir);
    ensureDir(tempDir);

    DownloadOpts opt;
    opt.referer = referer;
    opt.cookie = job.cookiesTxt.empty() ? L"" : cookieHeaderFrom(job.cookiesTxt);
    opt.threads = job.threads;
    opt.onLog = [](const std::wstring &t) { postLog(t, LK_DIM); };

    postLog(L"  下载视频轨...", LK_LINE);
    std::wstring vtmp = pathJoin(tempDir, L"video.mp4");
    opt.onProgress = [](double p, double speed, int active, int total) {
        std::wstring label = L"视频  *" + std::to_wstring(active) + L"/" + std::to_wstring(total);
        if (speed > 0.01) {
            wchar_t b[32];
            swprintf(b, 32, L"%.1fMB/s", speed);
            label += L"  "; label += b;
        }
        postProgress(p, label);
    };
    if (!downloadAny(videoUrl, vtmp, opt)) {
        removeDir(tempDir);
        postLog(L"× 视频下载失败", LK_FAIL);
        res->reason = L"视频下载失败";
        return false;
    }

    bool hasAudio = !audioUrl.empty();
    if (hasAudio) {
        postLog(L"  下载音频轨...", LK_LINE);
        std::wstring atmp = pathJoin(tempDir, L"audio.m4a");
        opt.onProgress = [](double p, double speed, int active, int total) {
            std::wstring label = L"音频  *" + std::to_wstring(active) + L"/" + std::to_wstring(total);
            if (speed > 0.01) {
                wchar_t b[32];
                swprintf(b, 32, L"%.1fMB/s", speed);
                label += L"  "; label += b;
            }
            postProgress(p, label);
        };
        if (!downloadAny(audioUrl, atmp, opt)) {
            postLog(L"  音频轨下载失败，仅保留视频", LK_WARN);
            hasAudio = false;
        }
    }

    bool finalOk = false;
    if (hasAudio) {
        postLog(L"  ffmpeg 合成音视频...", LK_LINE);
        postProgress(97, L"合成中");
        std::wstring cmd = quoteArg(ffmpegExe()) + L" -y -i " + quoteArg(vtmp) + L" -i " +
                           quoteArg(pathJoin(tempDir, L"audio.m4a")) +
                           L" -c copy -map 0:v:0 -map 1:a:0 " + quoteArg(finalPath);
        int rc2 = runChild(cmd, tempDir, [](const std::string &, bool) {}, NULL, 0, NULL);
        if (rc2 == 0 && pathExists(finalPath)) {
            finalOk = true;
        } else {
            postLog(L"  ffmpeg 合成失败(code=" + std::to_wstring(rc2) + L")，直接保留视频文件", LK_WARN);
        }
    }
    if (!finalOk) {
        CopyFileW(vtmp.c_str(), finalPath.c_str(), FALSE);
        finalOk = pathExists(finalPath);
    }
    removeDir(tempDir);
    res->ok = finalOk;
    if (!finalOk) res->reason = L"文件写入失败";
    if (finalOk) postProgress(100, L"完成");
    return finalOk;
}

static void jobRun(Job job, int qualityIdx)
{
    std::vector<Result> results;
    bool cookieUsed = !job.cookiesTxt.empty() && pathExists(job.cookiesTxt);
    (void)qualityIdx;

    for (size_t i = 0; i < job.urls.size(); i++) {
        if (g_stopFlag.load()) break;
        std::wstring raw = job.urls[i];
        std::wstring url = raw;
        Result res;
        res.ok = false;
        res.premium = false;

        postLog(L"", LK_LINE);
        postLog(L"  [" + std::to_wstring(i + 1) + L"/" + std::to_wstring(job.urls.size()) + L"] " + raw, LK_LINE);

        if (isShortLink(raw)) {
            postLog(L"  解析分享短链...", LK_DIM);
            url = resolveShortUrl(raw);
            std::wstring shown = url.size() > 80 ? url.substr(0, 77) + L"..." : url;
            postLog(L"  短链 -> " + shown, LK_DIM);
        }
        std::wstring norm = normalizeUrl(url);
        std::wstring lo = lowerStr(norm);

        bool ok = false;
        if (job.platform == PLAT_WEB) {
            ok = runWebScan(job, norm, raw, &res);
        } else if (lo.find(L"douyin.com") != std::wstring::npos ||
                   lo.find(L"kuaishou.com") != std::wstring::npos ||
                   lo.find(L"ks.com") != std::wstring::npos ||
                   lo.find(L"xiaohongshu.com") != std::wstring::npos) {
            ok = runPlaywright(job, norm, raw, &res);
        } else {
            int qBegin = startQualityIndex(job.qualityIdx);
            bool premSeen = false;
            for (int q = qBegin; q < 6; q++) {
                if (g_stopFlag.load()) break;
                if (runYtDlp(job, norm, q, job.outDir, &res)) { ok = true; break; }
                premSeen = premSeen || res.premium;
                if (g_stopFlag.load()) break;
                if (q < 5) postLog(L"  " + std::wstring(QUALITY_LABEL[q]) + L" 失败，降级尝试...", LK_WARN);
            }
            /* 任何一次尝试报过大会员限制都要保留下来：降级成功后仍要弹「需要大会员」提示 */
            res.premium = premSeen || res.premium;
            if (!ok && res.reason.empty()) res.reason = L"全部画质失败";
        }

        results.push_back(res);

        if (g_stopFlag.load()) {
            postLog(L"  已停止当前任务", LK_WARN);
            continue;
        }
        if (ok) {
            wchar_t msg[256];
            if (job.platform == PLAT_WEB)
                swprintf(msg, 256, L"下载完成");
            else
                swprintf(msg, 256, L"下载完成");
            Event e;
            e.type = EV_DONE;
            e.ok = true;
            e.text = msg;
            backendPost(e);
        } else {
            std::wstring reason = res.reason;
            if (res.premium && job.platform == PLAT_BILI)
                reason = L"全部画质失败（账号不是大会员）";
            if (reason.empty()) reason = L"下载失败";
            Event e;
            e.type = EV_DONE;
            e.ok = false;
            e.text = reason;
            backendPost(e);
        }
    }

    int okCount = 0;
    bool anyPremium = false;
    for (auto &r : results) {
        if (r.ok) okCount++;
        if (r.premium) anyPremium = true;
    }
    Event e;
    e.type = EV_ALLDONE;
    e.total = (int)results.size();
    e.okCount = okCount;
    e.cookieUsed = cookieUsed;
    e.ok = anyPremium;
    if (g_stopFlag.load()) e.extra = L"stopped";
    backendPost(e);
}

void backendStartJob(void)
{
    if (g_downloading) return;

    std::vector<std::wstring> urls = extractUrls(g_edUrl.text);
    if (urls.empty()) {
        g_modal.type = 3;
        g_modal.title = L"没找到视频链接";
        g_modal.sub = L"请粘贴完整 URL";
        g_modal.lines.clear();
        g_modal.lines.push_back({ L"输入框里没有可识别的 http(s) 链接。", LK_WARN });
        g_modal.lines.push_back({ L"请粘贴完整的视频地址，每行一个。", LK_DIM });
        g_modal.icon = 2;
        g_modal.twoButtons = FALSE;
        modalOpen(3);
        return;
    }

    /* 网页抓取必须给完整网址：输入框里没有 http(s) 链接时 extractUrls 会把普通文字当链接放进任务，
       结果浏览器打开 "B0xxxxx" 这种非法地址直接报 Protocol error */
    if (g_platform == PLAT_WEB) {
        std::vector<std::wstring> valid;
        int bad = 0;
        for (auto &u : urls) {
            std::wstring lo = lowerStr(u);
            if (lo.compare(0, 7, L"http://") == 0 || lo.compare(0, 8, L"https://") == 0) valid.push_back(u);
            else bad++;
        }
        if (valid.empty()) {
            g_modal.type = 3;
            g_modal.title = L"网址格式不对";
            g_modal.sub = L"网页抓取需要 http:// 或 https:// 开头的完整网址";
            g_modal.lines.clear();
            g_modal.lines.push_back({ L"输入框里的内容不是网址，无法用浏览器打开。", LK_WARN });
            g_modal.lines.push_back({ L"请到浏览器地址栏复制完整链接再粘贴，例如：", LK_DIM });
            g_modal.lines.push_back({ L"https://v.qq.com/x/cover/xxxx.html", LK_LINE });
            g_modal.icon = 2;
            g_modal.twoButtons = FALSE;
            modalOpen(3);
            return;
        }
        if (bad > 0) {
            logAppend(L"已忽略 " + std::to_wstring(bad) + L" 行不是网址的内容（网页抓取只接受 http/https 链接）", LK_WARN);
            urls.swap(valid);
        }
    }

    g_downloading = TRUE;
    g_stopping = FALSE;
    g_stopFlag = false;
    g_progress = 0;
    g_statusText = L"正在检测 Cookie...";
    logAppend(L"==================================================", LK_DIM);
    logAppend(L"开始下载 " + std::to_wstring(urls.size()) + L" 个视频...", LK_LINE);
    saveAppSettings();
    InvalidateRect(g_hwnd, NULL, FALSE);

    Job job;
    job.platform = g_platform;
    job.urls = urls;
    job.outDir = g_outDir;
    ensureDir(job.outDir);
    job.qualityIdx = g_qualityIdx;
    job.threads = THREAD_COUNTS[g_threadsIdx];
    job.subs = g_subs != 0;
    job.images = g_images != 0;
    job.imgW = _wtoi(g_edW.text.c_str());
    job.imgH = _wtoi(g_edH.text.c_str());
    if (job.imgW < 1) job.imgW = 340;
    if (job.imgH < 1) job.imgH = 185;
    job.cookiesTxt = L"";

    int threads = job.threads;
    logAppend(L"多线程: " + std::to_wstring(threads) + L" 线程并发下载", LK_DIM);

    std::thread([job]() {
        Job j = job;
        /* 1) Cookie 预检 */
        CookieSummary cs;
        bool scanned = ensureCookieForJob(&cs);
        if (scanned) {
            if (cs.hasLogin) {
                std::vector<std::wstring> plats;
                if (cs.bili) plats.push_back(L"B站");
                if (cs.douyin) plats.push_back(L"抖音");
                if (cs.ks) plats.push_back(L"快手");
                if (cs.xhs) plats.push_back(L"小红书");
                std::wstring p;
                for (size_t i = 0; i < plats.size(); i++) { if (i) p += L"/"; p += plats[i]; }
                postLog(L"已检测到有效登录 Cookie（" + p + L"）", LK_OK);
                j.cookiesTxt = cs.cookiesTxt;
            } else if (cs.ok > 0) {
                if (cs.browser == L"cookies.txt")
                    postLog(L"已加载 cookies.txt（" + std::to_wstring(cs.ok) + L" 条），但不含 B站/抖音登录态，将以游客身份下载", LK_WARN);
                else
                    postLog(L"Cookie 解密成功（" + std::to_wstring(cs.ok) + L"/" + std::to_wstring(cs.total) +
                            L"），但 Chrome 未登录 B站/抖音，将以游客身份下载", LK_WARN);
            } else {
                postLog(L"未检测到 Cookie，将以游客身份下载", LK_WARN);
            }
        } else {
            postLog(L"未找到 Cookie，将以游客身份下载", LK_DIM);
        }

        if (!g_stopFlag.load()) {
            Event se;
            se.type = EV_STATUSTEXT;
            se.text = L"正在下载...";
            backendPost(se);
            jobRun(j, j.qualityIdx);
        } else {
            Event e;
            e.type = EV_ALLDONE;
            e.total = 0;
            e.okCount = 0;
            backendPost(e);
        }
    }).detach();
}

void backendStopJob(void)
{
    if (!g_downloading) return;
    g_stopping = TRUE;
    g_stopFlag = true;
    logAppend(L"正在停止...", LK_WARN);
    {
        std::lock_guard<std::mutex> lk(g_procMutex);
        if (g_activeProcess) TerminateProcess(g_activeProcess, 1);
    }
    g_statusText = L"正在停止...";
    InvalidateRect(g_hwnd, NULL, FALSE);
}

// ==================================================================== 启动自检

static void detectStatus(void)
{
    std::wstring out;
    int rc = runChild(quoteArg(ytdlpExe()) + L" --version", appDir(),
                      [](const std::string &, bool) {}, &out, 20000, NULL);
    std::wstring ver = rc == 0 ? trimWs(splitLines(out).empty() ? L"" : splitLines(out)[0]) : L"";
    Event e;
    e.type = EV_STATUS;
    e.ok = !ver.empty();
    e.text = ver;
    std::wstring ff = ffmpegExe();
    e.extra = pathExists(ff) ? ff : L"";
    backendPost(e);
}

void backendInit(HWND hwnd)
{
    g_hwnd = hwnd;
    g_evtHwnd = hwnd;
    SetEnvironmentVariableW(L"PYTHONIOENCODING", L"utf-8");
    SetEnvironmentVariableW(L"PYTHONUTF8", L"1");
}

/* 清理上次异常退出（下载中直接关窗口/断电）遗留的 .part_* 临时目录。
   启动时还没有任何下载任务，可直接删；只在下载目录的一级子目录里找，不动其它文件 */
void cleanupStaleParts(const std::wstring &dir)
{
    if (dir.empty() || !pathExists(dir)) return;
    /* 只清 30 分钟前的旧目录：若用户双开了本程序，第二个实例启动时不能把第一个实例
       正在下载的 .part_* 分块删掉 */
    FILETIME nowFt;
    GetSystemTimeAsFileTime(&nowFt);
    ULONGLONG now = ((ULONGLONG)nowFt.dwHighDateTime << 32) | nowFt.dwLowDateTime;
    const ULONGLONG staleTicks = 30ULL * 60ULL * 10000000ULL;   /* 30 分钟（100ns 单位） */
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pathJoin(dir, L".part_*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        ULONGLONG last = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        if (now > last && now - last >= staleTicks)
            removeDir(pathJoin(dir, fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void backendDetect(void)
{
    std::thread([]() {
        postLog(L"==================================================", LK_DIM);
        detectStatus();
    }).detach();
}

// ==================================================================== 事件分派（主线程）

static void statusTextSet(const std::wstring &s)
{
    g_statusText = s;
}

void backendDrain(void)
{
    std::deque<Event> local;
    {
        std::lock_guard<std::mutex> lk(g_evtMutex);
        local.swap(g_evts);
    }
    for (auto &e : local) {
        switch (e.type) {
        case EV_LOG:
            logAppend(e.text, e.kind);
            break;
        case EV_PROGRESS: {
            g_progress = e.pct;
            wchar_t b[256];
            swprintf(b, 256, L"[%ls] %.1f%%", e.label.c_str(), e.pct);
            statusTextSet(b);
            break;
        }
        case EV_DONE:
            logAppend(std::wstring(e.ok ? L"  OK  " : L"  ×  ") + e.text, e.ok ? LK_OK : LK_FAIL);
            break;
        case EV_ALLDONE: {
            g_downloading = FALSE;
            g_stopping = FALSE;
            g_stopFlag = false;
            int total = e.total, okCount = e.okCount;
            if (e.extra == L"stopped") {
                statusTextSet(L"已停止");
                logAppend(L"已按用户操作停止下载", LK_WARN);
            } else if (total == 0) {
                statusTextSet(L"失败  |  0 个任务完成");
                g_progress = 0;
                logAppend(L"× 下载失败：没有任何任务完成，失败原因见上方日志", LK_FAIL);
            } else if (okCount == total) {
                wchar_t b[160];
                swprintf(b, 160, L"完成  |  成功 %d/%d", okCount, total);
                statusTextSet(b);
                g_progress = 100;
                logAppend(L"全部下载完成！成功 " + std::to_wstring(okCount) + L"/" + std::to_wstring(total), LK_OK);
            } else {
                wchar_t b[160];
                swprintf(b, 160, L"部分失败  |  成功 %d/%d", okCount, total);
                statusTextSet(b);
                logAppend(L"下载结束：成功 " + std::to_wstring(okCount) + L"，失败 " +
                          std::to_wstring(total - okCount), LK_WARN);
            }
            if (okCount > 0)
                logAppend(e.cookieUsed ? L"本次下载已携带登录 Cookie" : L"本次下载未使用 Cookie（游客身份）",
                          e.cookieUsed ? LK_OK : LK_DIM);

            if (e.ok && g_platform == PLAT_BILI) {
                g_modal.type = 2;
                g_modal.title = L"需要 B站 大会员";
                g_modal.sub = L"1080p60 / 4K 需要大会员";
                g_modal.icon = 2;
                g_modal.lines.clear();
                bool cookieOn = g_cookie.valid && g_cookie.hasLogin;
                if (cookieOn) {
                    g_modal.lines.push_back({ L"你的 B站 账号已登录（Chrome Cookie 已导入），但不是大会员", LK_WARN });
                    g_modal.lines.push_back({ L"1080p60 / 4K 为 B站大会员专属，已自动降级到免费可下载的画质。", LK_LINE });
                    g_modal.lines.push_back({ L"", LK_DIM });
                    g_modal.lines.push_back({ L"如需大会员画质，请：", LK_LINE });
                    g_modal.lines.push_back({ L"  1. 开通 B站 大会员", LK_LINE });
                    g_modal.lines.push_back({ L"  2. 在 Chrome 浏览器登录", LK_LINE });
                    g_modal.lines.push_back({ L"  3. 重新导入 Cookie", LK_LINE });
                    g_modal.lines.push_back({ L"  4. 再次下载", LK_LINE });
                } else {
                    g_modal.lines.push_back({ L"1080p60 及以上画质需要 B站大会员才能下载", LK_WARN });
                    g_modal.lines.push_back({ L"请点击「导入 Cookie」→ 扫描成功后再次下载", LK_LINE });
                }
                g_modal.twoButtons = FALSE;
                modalOpen(2);
            }
            break;
        }
        case EV_STATUSTEXT:
            statusTextSet(e.text.empty() ? (g_downloading ? L"正在下载..." : L"就绪") : e.text);
            break;
        case EV_STATUS: {            g_ytdlpOk = e.ok;
            g_ytdlpVer = e.text;
            g_ffmpegOk = !e.extra.empty();
            g_ffmpegPath = e.extra;
            logAppend(std::wstring(L"yt-dlp: ") + (e.ok ? e.text : L"未找到"), e.ok ? LK_OK : LK_FAIL);
            logAppend(std::wstring(L"ffmpeg: ") + (e.extra.empty() ? L"MISSING" : e.extra),
                      e.extra.empty() ? LK_FAIL : LK_OK);
            logAppend(L"默认下载目录: " + g_outDir, LK_LINE);
            logAppend(L"==================================================", LK_DIM);
            if (!e.ok) logAppend(L"× 未找到 yt-dlp，B站等站点无法下载（请检查 video\\tools\\yt-dlp.exe）", LK_WARN);
            if (e.extra.empty()) logAppend(L"× 未找到 ffmpeg，音视频合成将不可用", LK_WARN);
            break;
        }
        case EV_COOKIE: {
            /* 扫描结果由主线程落到 g_cookie，worker 不再直接改 UI 状态 */
            std::wstring jsonCopy;
            {
                std::lock_guard<std::mutex> lk(g_cookieMutex);
                if (g_cookiePending) {
                    applyCookieSummary(g_pendingCookie);
                    g_lastScanTick = g_cookieTs;
                    g_cookiePending = false;
                }
                jsonCopy = g_cookieJson;
            }
            if (g_cookie.valid) {
                if (g_cookie.hasLogin) {
                    std::vector<std::wstring> plats;
                    if (g_cookie.platBili) plats.push_back(L"B站");
                    if (g_cookie.platDouyin) plats.push_back(L"抖音");
                    if (g_cookie.platKs) plats.push_back(L"快手");
                    if (g_cookie.platXhs) plats.push_back(L"小红书");
                    std::wstring p;
                    for (size_t i = 0; i < plats.size(); i++) { if (i) p += L"/"; p += plats[i]; }
                    logAppend(L"Cookie 扫描: " + std::to_wstring(g_cookie.ok) + L"/" +
                              std::to_wstring(g_cookie.total) + L" 成功，含登录态（" + p + L"）", LK_OK);
                    logAppend(L"Cookie 已保存，开始下载时将自动使用", LK_OK);
                } else if (g_cookie.ok > 0) {
                    logAppend(L"Cookie 扫描: " + std::to_wstring(g_cookie.ok) + L"/" +
                              std::to_wstring(g_cookie.total) + L"，但未登录 B站/抖音", LK_WARN);
                } else {
                    logAppend(L"Cookie 扫描: 没有读到可用 Cookie", LK_FAIL);
                }
                if (e.extra == L"report" && !jsonCopy.empty()) {
                    CookieSummary cs = parseCookieJson(jsonCopy, toUtf8(jsonCopy));
                    buildCookieReport(cs);
                    g_modal.twoButtons = FALSE;
                    g_modal.yesLabel.clear();
                    g_modal.noLabel.clear();
                    g_confirmAction = 0;
                    if (cs.appBound && cs.ok == 0) {
                        /* Chrome 127+ App-Bound 加密：主按钮改为选择 cookies.txt 文件 */
                        g_modal.twoButtons = TRUE;
                        g_modal.yesLabel = L"选择 cookies.txt…";
                        g_modal.noLabel = L"取消";
                        g_confirmAction = 3;
                    }
                    modalOpen(1);
                }
            }
            break;
        }
        default:
            break;
        }
    }
    if (!local.empty()) InvalidateRect(g_hwnd, NULL, FALSE);
}

void backendShutdown(void)
{
    g_stopFlag = true;
    {
        std::lock_guard<std::mutex> lk(g_procMutex);
        if (g_activeProcess) TerminateProcess(g_activeProcess, 1);
    }
}
