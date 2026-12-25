/* ============================================================================
 *  backend.cpp —— 扫描 / 清理 / 回收站 / 指定清除 / 目录映射表解析
 *  全部耗时操作放在工作线程里，通过 PostMessage 回传进度与结果
 * ==========================================================================*/
#include "app.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <winsvc.h>

#ifndef CSIDL_DOWNLOADS
#define CSIDL_DOWNLOADS 0x0018
#endif
/* 回收站不可用（配额、已关闭、可移动盘）时系统会改为永久删除；这个标志强制弹系统确认，避免静默销毁 */
#ifndef FOF_WANTNUKEWARNING
#define FOF_WANTNUKEWARNING 0x00004000
#endif
#include <shellapi.h>
#include <process.h>
#include <map>
#include <set>
#include <cwctype>

/* 全局取消标志：关窗/取消按钮置位后，各遍历循环尽快退出 */
volatile LONG g_cancelRequest = 0;
HANDLE g_workerThread = NULL;
DWORD  g_scanStartTick = 0;

void RequestCancel(void)
{
    InterlockedExchange(&g_cancelRequest, 1);
}

bool WaitWorkerDone(DWORD ms)
{
    HANDLE h = (HANDLE)InterlockedCompareExchangePointer((PVOID *)&g_workerThread, NULL, g_workerThread);
    if (!h) return true;
    bool ok = WaitForSingleObject(h, ms) == WAIT_OBJECT_0;
    CloseHandle(h);
    return ok;
}

/* 长路径：>=248 字符时补 \\?\ 前缀，FindFirst/属性/删除全部走这里 */
static std::wstring FsPath(const std::wstring &p)
{
    if (p.size() < 248) return p;
    if (p.size() >= 4 && p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.size() >= 2 && p[1] == L':') return L"\\\\?\\" + p;
    return p;
}

/* 排除名单（实现见文件后半段）：命中前缀的路径扫描置灰、清理跳过 */
bool ExcludeHit(const std::wstring &path);
int  ExcludeCount(void);
std::wstring ExcludeFile(void);
void ExcludeEnsureFile(void);

/* 批量目录枚举：信息级别降到 BASIC（不取短名），并启用大缓冲读取 */
static HANDLE FindFirstEx(const std::wstring &pattern, WIN32_FIND_DATAW *fd)
{
    HANDLE h = FindFirstFileExW(FsPath(pattern).c_str(), FindExInfoBasic, fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) return h;
    return FindFirstFileW(FsPath(pattern).c_str(), fd);
}

/* ------------------------------------------------------------------ 路径 */
static std::wstring GetEnvStr(const wchar_t *name, const std::wstring &def)
{
    wchar_t buf[512];
    DWORD n = GetEnvironmentVariableW(name, buf, 512);
    if (n == 0 || n >= 512) return def;
    return std::wstring(buf, n);
}

std::wstring HomeDir(void)
{
    return GetEnvStr(L"USERPROFILE", L"C:\\Users\\Default");
}

static std::wstring SysRoot(void)   { return GetEnvStr(L"SystemRoot", L"C:\\Windows"); }
static std::wstring LocalDir(void) { return GetEnvStr(L"LOCALAPPDATA", HomeDir() + L"\\AppData\\Local"); }
static std::wstring RoamDir(void)  { return GetEnvStr(L"APPDATA", HomeDir() + L"\\AppData\\Roaming"); }
static std::wstring ProgData(void) { return GetEnvStr(L"ProgramData", L"C:\\ProgramData"); }
static std::wstring UserTemp(void) { return GetEnvStr(L"TEMP", LocalDir() + L"\\Temp"); }

static std::wstring JoinPath(const std::wstring &a, const std::wstring &b)
{
    if (a.empty()) return b;
    if (a[a.size() - 1] == L'\\') return a + b;
    return a + L"\\" + b;
}

static bool PathExists(const std::wstring &p)
{
    DWORD attr;
    if (p.empty()) return false;
    attr = GetFileAttributesW(FsPath(p).c_str());
    return attr != INVALID_FILE_ATTRIBUTES;
}

static bool PathIsDir(const std::wstring &p)
{
    DWORD attr;
    if (p.empty()) return false;
    attr = GetFileAttributesW(FsPath(p).c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring LowerCase(const std::wstring &s)
{
    std::wstring r = s;
    for (size_t i = 0; i < r.size(); i++)
        if (r[i] >= L'A' && r[i] <= L'Z') r[i] = (wchar_t)(r[i] - L'A' + L'a');
    return r;
}

static std::wstring BaseName(const std::wstring &p)
{
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}

/* 个人目录白名单：这些目录及其内部一律不清理
   SHGetFolderPath 一次要好几毫秒，以前每次判定都重跑一遍，这里只算一次。
   用 INIT_ONCE 初始化：扫描是多线程的，函数内静态变量的守卫在 MinGW 下不可靠 */
static std::vector<std::wstring> g_protectedDirList;
static INIT_ONCE g_protOnce = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK ProtectedDirsInit(PINIT_ONCE, PVOID, PVOID *)
{
    struct { int csidl; } items[] = {
        { CSIDL_PERSONAL }, { CSIDL_DESKTOPDIRECTORY }, { CSIDL_DOWNLOADS }
    };
    for (size_t i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
        wchar_t buf[MAX_PATH * 2] = {0};
        if (SHGetFolderPathW(NULL, items[i].csidl, NULL, 0, buf) == S_OK)
            g_protectedDirList.push_back(LowerCase(buf));
    }
    /* 图片 / 视频 / 音乐：CSIDL 里没有独立项，按约定目录补上 */
    {
        wchar_t myPics[MAX_PATH * 2] = {0};
        if (SHGetFolderPathW(NULL, CSIDL_MYPICTURES, NULL, 0, myPics) == S_OK) {
            std::wstring pic = LowerCase(myPics);
            std::wstring parent = pic.substr(0, pic.find_last_of(L'\\'));
            g_protectedDirList.push_back(pic);
            g_protectedDirList.push_back(JoinPath(parent, L"videos"));
            g_protectedDirList.push_back(JoinPath(parent, L"music"));
            g_protectedDirList.push_back(JoinPath(parent, L"视频"));
            g_protectedDirList.push_back(JoinPath(parent, L"音乐"));
        }
    }
    return TRUE;
}

static const std::vector<std::wstring> &ProtectedDirs(void)
{
    InitOnceExecuteOnce(&g_protOnce, ProtectedDirsInit, NULL, NULL);
    return g_protectedDirList;
}

static bool IsProtectedPath(const std::wstring &dir)
{
    const std::vector<std::wstring> &list = ProtectedDirs();
    std::wstring target = LowerCase(dir);
    for (size_t i = 0; i < list.size(); i++) {
        if (target == list[i]) return true;
        if (target.size() > list[i].size() && target.compare(0, list[i].size(), list[i]) == 0 &&
            (target[list[i].size()] == L'\\'))
            return true;
    }
    return false;
}

/* TEMP 环境变量可能被改到任意位置；只有看起来确实像临时目录才允许清理：
   不是盘根、不是受保护目录，且目录名是 temp/tmp 或位于 %LOCALAPPDATA% 之下 */
static bool TempDirLooksSane(const std::wstring &raw)
{
    std::wstring p = raw;
    while (p.size() > 3 && (p[p.size() - 1] == L'\\' || p[p.size() - 1] == L'/')) p.erase(p.size() - 1);
    if (p.size() < 4) return false;                      /* "D:\" 这种盘根直接拒绝 */
    if (p[1] != L':') return false;                      /* 只认本机绝对路径 */
    if (IsProtectedPath(p)) return false;

    std::wstring base = LowerCase(BaseName(p));
    if (base == L"temp" || base == L"tmp") return true;

    {
        std::wstring local = LowerCase(LocalDir());
        std::wstring low = LowerCase(p);
        if (!local.empty() && low.size() > local.size() + 1 &&
            low.compare(0, local.size(), local) == 0 && low[local.size()] == L'\\')
            return true;
    }
    return false;
}

/* ------------------------------------------------------------------ 尺寸 */
struct MeasureInfo {
    i64  size;
    i64  files;
    int  errors;
    bool truncated;
    MeasureInfo() : size(0), files(0), errors(0), truncated(false) {}
};

#define MAX_ENTRIES 200000

/* ------------------------------------------------------------ 测量结果缓存
   同一进程内，目录根的「最后写入时间」没变且距上次测量不到 3 分钟，直接复用。
   .gradle（5 GB）、浏览器缓存这类大目录第二次扫描就不用再走一遍遍历。 */
struct MeasCacheEntry {
    FILETIME mtime;
    DWORD    stamp;
    i64      size, files;
    int      errors;
    bool     truncated;
};

static std::map<std::wstring, MeasCacheEntry> g_measCache;
static CRITICAL_SECTION g_measLock;
static INIT_ONCE g_measOnce = INIT_ONCE_STATIC_INIT;
static volatile LONG g_measEpoch = 0;      /* 清理后 +1，让旧条目整体失效 */

static BOOL CALLBACK MeasCacheInit(PINIT_ONCE, PVOID, PVOID *)
{
    InitializeCriticalSection(&g_measLock);
    return TRUE;
}

static void MeasLock(void)
{
    InitOnceExecuteOnce(&g_measOnce, MeasCacheInit, NULL, NULL);
    EnterCriticalSection(&g_measLock);
}

static void MeasUnlock(void)
{
    LeaveCriticalSection(&g_measLock);
}

/* 取目录根的写入时间：拿不到就返回 FALSE（调用方跳过缓存） */
static bool RootStamp(const std::wstring &root, FILETIME *ft)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(FsPath(root).c_str(), GetFileExInfoStandard, &fad)) return false;
    *ft = fad.ftLastWriteTime;
    return true;
}

static bool CacheLookup(const std::wstring &root, const FILETIME &ft, MeasureInfo *out)
{
    std::map<std::wstring, MeasCacheEntry>::iterator it;
    bool hit = false;
    DWORD now = GetTickCount();

    MeasLock();
    it = g_measCache.find(root);
    if (it != g_measCache.end()) {
        const MeasCacheEntry &e = it->second;
        if (e.mtime.dwLowDateTime == ft.dwLowDateTime &&
            e.mtime.dwHighDateTime == ft.dwHighDateTime &&
            (DWORD)(now - e.stamp) < 180000u) {
            out->size = e.size; out->files = e.files;
            out->errors = e.errors; out->truncated = e.truncated;
            hit = true;
        }
    }
    MeasUnlock();
    return hit;
}

static void CacheStore(const std::wstring &root, const FILETIME &ft, const MeasureInfo &m)
{
    MeasCacheEntry e;
    e.mtime = ft;
    e.stamp = GetTickCount();
    e.size = m.size; e.files = m.files;
    e.errors = m.errors; e.truncated = m.truncated;

    MeasLock();
    g_measCache[root] = e;
    // 条目数控制：超过 4000 条直接清空，避免长时间挂机无限增长
    if (g_measCache.size() > 4000) g_measCache.clear();
    MeasUnlock();
}

/* 清理后调用：把指定前缀下的缓存条目全部丢掉，避免局部重测读到旧值 */
static void DropMeasureCache(const std::wstring &prefixLower)
{
    std::map<std::wstring, MeasCacheEntry>::iterator it;
    MeasLock();
    for (it = g_measCache.begin(); it != g_measCache.end();) {
        std::wstring key = it->first;
        std::transform(key.begin(), key.end(), key.begin(), towlower);
        /* prefixLower 为空 = 清空全部缓存（此前的条件把空前缀当成“不匹配”，导致全部失效调用从未生效） */
        if (prefixLower.empty() || key.compare(0, prefixLower.size(), prefixLower) == 0)
            g_measCache.erase(it++);
        else ++it;
    }
    MeasUnlock();
}

static MeasureInfo MeasureDir(const std::wstring &root)
{
    MeasureInfo m;
    std::vector<std::wstring> stack;
    std::wstring full;
    int entries = 0;
    FILETIME stamp;
    bool haveStamp = false;

    if (!g_cancelRequest && RootStamp(root, &stamp)) {
        if (CacheLookup(root, stamp, &m)) return m;
        haveStamp = true;
    }

    stack.push_back(root);

    while (!stack.empty()) {
        std::wstring dir = stack.back();
        stack.pop_back();
        if (g_cancelRequest) { m.errors++; return m; }

        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstEx(JoinPath(dir, L"*"), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            m.errors++;
            continue;
        }
        do {
            const wchar_t *cname = fd.cFileName;
            if (cname[0] == L'.' && (cname[1] == 0 || (cname[1] == L'.' && cname[2] == 0))) continue;
            entries++;
            if (entries > MAX_ENTRIES) { m.truncated = true; break; }

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* 跳过链接/联接 */
            full.assign(dir);
            if (!full.empty() && full[full.size() - 1] != L'\\') full.push_back(L'\\');
            full.append(cname);
            if (ExcludeHit(full)) continue;   /* 排除名单命中的子目录/文件：不计入体积，清理时同样跳过 */
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(full);
            } else {
                m.size += (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
                m.files++;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (m.truncated) break;
    }
    /* 截断的结果不缓存：否则 3 分钟内再扫还是偏小的旧数字 */
    if (haveStamp && m.errors == 0 && !m.truncated && !g_cancelRequest)
        CacheStore(root, stamp, m);
    return m;
}

static void MeasureFilesIn(const std::wstring &dir, const std::wstring &prefixA,
                           const std::wstring &prefixB, const std::wstring &suffix, MeasureInfo &m)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstEx(JoinPath(dir, L"*"), &fd);
    if (h == INVALID_HANDLE_VALUE) { m.errors++; return; }
    bool useFilter = !prefixA.empty() || !prefixB.empty() || !suffix.empty();
    do {
        if (g_cancelRequest) break;
        std::wstring name = fd.cFileName;
        std::wstring lower;
        if (name == L"." || name == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        lower = LowerCase(name);
        bool hit = !useFilter;
        if (!prefixA.empty() && lower.compare(0, prefixA.size(), prefixA) == 0) hit = true;
        if (!prefixB.empty() && lower.compare(0, prefixB.size(), prefixB) == 0) hit = true;
        if (!hit) continue;
        if (!suffix.empty() && (lower.size() < suffix.size() ||
                                lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) != 0))
            continue;
        if (ExcludeHit(JoinPath(dir, name))) continue;

        m.size += (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
        m.files++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* --------------------------------------------------------------- 回收站 */
/* 走 shell32 原生接口：不用起 PowerShell（原来每条都要几百毫秒到几秒）
   逐盘查询，顺带给出「C: 1.0 MB · D: 3.0 MB」的分盘明细 */
static bool MeasureRecycle(i64 &sizeOut, std::wstring *detail = NULL)
{
    SHQUERYRBINFO info;
    i64 total = 0;
    wchar_t root[8] = { 0, L':', L'\\', 0, 0, 0, 0, 0 };
    int c;

    sizeOut = 0;
    if (detail) detail->clear();
    for (c = L'A'; c <= L'Z'; c++) {
        DWORD type;
        root[0] = (wchar_t)c;
        type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        ZeroMemory(&info, sizeof(info));
        info.cbSize = sizeof(info);
        if (FAILED(SHQueryRecycleBinW(root, &info))) continue;
        if (info.i64Size <= 0) continue;
        total += (i64)info.i64Size;
        if (detail) {
            if (!detail->empty()) *detail += L"　·　";
            detail->append(root, 2);
            *detail += L" " + FmtBytes((i64)info.i64Size);
        }
    }
    if (total == 0) {
        /* 分盘查询拿不到时退回整机查询 */
        ZeroMemory(&info, sizeof(info));
        info.cbSize = sizeof(info);
        if (FAILED(SHQueryRecycleBinW(NULL, &info))) return false;
        total = (i64)info.i64Size;
    }
    sizeOut = total;
    return true;
}

/* 逐盘清空回收站：只处理有内容的本地盘/可移动盘，一个盘失败不影响其它盘，
   避免 SHERB 传 NULL 把没打算清的盘（如插入的 U 盘）一并清掉 */
static bool EmptyRecycle(std::wstring &err)
{
    wchar_t root[8] = { 0, L':', L'\\', 0, 0, 0, 0, 0 };
    int okCount = 0, failCount = 0, c;
    bool anyQueryFailed = false;

    for (c = L'A'; c <= L'Z'; c++) {
        DWORD type;
        SHQUERYRBINFO info;
        HRESULT hr;

        root[0] = (wchar_t)c;
        type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;

        ZeroMemory(&info, sizeof(info));
        info.cbSize = sizeof(info);
        if (FAILED(SHQueryRecycleBinW(root, &info))) { anyQueryFailed = true; continue; }
        if (info.i64Size <= 0 && info.i64NumItems == 0) continue;   /* 本来就是空的，跳过 */

        hr = SHEmptyRecycleBinW(NULL, root,
                                SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
        if (SUCCEEDED(hr)) {                   /* 本来就空时返回 S_FALSE，也算成功 */
            okCount++;
        } else {
            failCount++;
            if (err.empty()) {
                wchar_t buf[128];
                swprintf(buf, 128, L"清空 %s 回收站失败（0x%08X）", root, (unsigned)hr);
                err = buf;
            }
        }
    }
    /* 分盘查询有条目级失败且一盘都没清成时，退回全机口径兜底一次，
       避免 MeasureRecycle 用全机接口能显示占用、这里却当成“没有可清的”直接报成功 */
    if (okCount == 0 && failCount == 0 && anyQueryFailed) {
        SHQUERYRBINFO info;
        ZeroMemory(&info, sizeof(info));
        info.cbSize = sizeof(info);
        if (SUCCEEDED(SHQueryRecycleBinW(NULL, &info)) && (info.i64Size > 0 || info.i64NumItems > 0)) {
            HRESULT hr = SHEmptyRecycleBinW(NULL, NULL,
                                            SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
            if (SUCCEEDED(hr)) okCount++;
            else { failCount++; err = L"清空回收站失败"; }
        }
    }
    (void)okCount;
    return failCount == 0;
}

/* ------------------------------------------------------------------ 目录 */
/* 删除目录内容。分两阶段：先把这一层的条目收集到内存再关闭枚举句柄，然后逐个删，
   避免“边枚举边删”在部分文件系统上让 FindNextFile 跳过条目导致目录删不干净。
   每个条目都复查排除名单，命中即整项跳过（目录则连同内部一起跳过）。 */
static void DeleteTree(const std::wstring &dir, CleanReport &rep,
                       std::vector<std::pair<std::wstring, std::wstring> > &failures, int depth = 0)
{
    struct TreeItem { std::wstring name; DWORD attr; i64 size; };
    std::vector<TreeItem> items;
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (g_cancelRequest) { if (rep.note.empty()) rep.note = L"已取消，未清理完"; return; }
    if (depth > 128) {
        rep.failed++;
        if (failures.size() < 60) failures.push_back(std::make_pair(dir, L"目录层级过深，已跳过"));
        return;
    }
    h = FindFirstEx(JoinPath(dir, L"*"), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        rep.failed++;
        if (failures.size() < 60) failures.push_back(std::make_pair(dir, L"没有访问权限"));
        return;
    }
    do {
        TreeItem it;
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 ||
            (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* 链接/联接不跟进也不删 */
        it.name = fd.cFileName;
        it.attr = fd.dwFileAttributes;
        it.size = (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
        items.push_back(it);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    for (size_t k = 0; k < items.size(); k++) {
        std::wstring full;
        if (g_cancelRequest) { if (rep.note.empty()) rep.note = L"已取消，未清理完"; break; }
        full = JoinPath(dir, items[k].name);
        if (ExcludeHit(full)) continue;     /* 排除名单：连同内部一起保留 */

        if (items[k].attr & FILE_ATTRIBUTE_DIRECTORY) {
            DeleteTree(full, rep, failures, depth + 1);
            if (g_cancelRequest) break;
            SetFileAttributesW(FsPath(full).c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!RemoveDirectoryW(FsPath(full).c_str())) {
                rep.failed++;
                if (failures.size() < 60)
                    failures.push_back(std::make_pair(full, L"目录内有文件被占用，未能删除"));
            }
        } else {
            SetFileAttributesW(FsPath(full).c_str(), FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(FsPath(full).c_str())) {
                rep.freed += items[k].size;
                rep.files++;
            } else {
                rep.failed++;
                if (failures.size() < 60)
                    failures.push_back(std::make_pair(full, L"文件被占用或无权限"));
            }
        }
    }
}

/* --------------------------------------------------------------- 分类定义 */
static CleanTarget MakeDirTarget(const std::wstring &label, const std::wstring &dir, bool admin)
{
    CleanTarget t;
    t.label = label;
    t.path = dir;
    t.kind = TK_DIR;
    t.admin = admin;
    t.exists = false;
    t.truncated = false;
    t.size = 0;
    t.files = 0;
    t.errors = 0;
    return t;
}

static CleanTarget MakeFileTarget(const std::wstring &label, const std::wstring &dir, bool admin)
{
    CleanTarget t = MakeDirTarget(label, dir, admin);
    t.kind = TK_FILES;
    return t;
}

std::vector<CleanCategory> BuildCatalog(void)
{
    std::vector<CleanCategory> cats;
    CleanCategory c;

    /* 1. Windows 临时目录 */
    c.id = L"windows-temp";
    c.name = L"Windows 临时目录";
    c.desc = L"系统级临时文件与更新残留，通常由 SYSTEM 或安装程序创建。";
    c.risk = RISK_LOW; c.safe = false; c.admin = true;
    c.available = false; c.requiresAdmin = true;
    c.size = 0; c.files = 0; c.truncated = false;
    c.targets.clear();
    c.targets.push_back(MakeDirTarget(L"Windows\\Temp", JoinPath(SysRoot(), L"Temp"), true));
    cats.push_back(c);

    /* 2. 用户临时目录 */
    c.id = L"user-temp";
    c.name = L"当前用户临时目录";
    c.desc = L"当前账户产生的临时文件，正在使用中的文件会自动跳过。";
    c.risk = RISK_LOW; c.safe = true; c.admin = false;
    c.requiresAdmin = false;
    c.targets.clear();
    c.targets.push_back(MakeDirTarget(L"用户 Temp", UserTemp(), false));
    cats.push_back(c);

    /* 3. 回收站 */
    c.id = L"recycle-bin";
    c.name = L"回收站";
    c.desc = L"已删除但仍占用磁盘空间的文件，清空后无法恢复。清空会逐盘处理各本地盘与可移动盘。";
    c.risk = RISK_MEDIUM; c.safe = false; c.admin = false;
    c.requiresAdmin = false;
    c.targets.clear();
    {
        CleanTarget t;
        t.label = L"回收站";
        t.path = L"所有本地磁盘";
        t.kind = TK_RECYCLE;
        t.admin = false; t.exists = true; t.size = 0; t.files = 0; t.errors = 0; t.truncated = false;
        c.targets.push_back(t);
    }
    cats.push_back(c);

    /* 4. 系统缓存 */
    c.id = L"system-cache";
    c.name = L"系统缓存";
    c.desc = L"缩略图、图标、字体缓存与错误报告，删除后系统会自动重建。";
    c.risk = RISK_LOW; c.safe = true; c.admin = false;
    c.requiresAdmin = false;
    c.targets.clear();
    c.targets.push_back(MakeFileTarget(L"缩略图 / 图标缓存",
                                       JoinPath(LocalDir(), L"Microsoft\\Windows\\Explorer"), false));
    c.targets.push_back(MakeDirTarget(L"系统网络缓存",
                                      JoinPath(LocalDir(), L"Microsoft\\Windows\\INetCache"), false));
    c.targets.push_back(MakeDirTarget(L"错误报告（当前用户）",
                                      JoinPath(LocalDir(), L"Microsoft\\Windows\\WER"), false));
    c.targets.push_back(MakeDirTarget(L"错误报告（系统）",
                                      JoinPath(ProgData(), L"Microsoft\\Windows\\WER"), true));
    c.targets.push_back(MakeDirTarget(L"系统字体缓存",
                                      JoinPath(SysRoot(), L"ServiceProfiles\\LocalService\\AppData\\Local\\FontCache"),
                                      true));
    cats.push_back(c);

    /* 5. Windows 更新缓存 */
    c.id = L"windows-update";
    c.name = L"Windows 更新缓存";
    c.desc = L"已下载的更新安装包，清空后需要时 Windows 会重新下载。";
    c.risk = RISK_LOW; c.safe = false; c.admin = true;
    c.requiresAdmin = true;
    c.targets.clear();
    c.targets.push_back(MakeDirTarget(L"更新下载缓存",
                                      JoinPath(SysRoot(), L"SoftwareDistribution\\Download"), true));
    cats.push_back(c);

    /* 6. 传递优化缓存 */
    c.id = L"delivery-optimization";
    c.name = L"传递优化缓存";
    c.desc = L"更新与应用下载时的点对点缓存，删除不影响已安装内容。";
    c.risk = RISK_LOW; c.safe = true; c.admin = true;
    c.requiresAdmin = true;
    c.targets.clear();
    c.targets.push_back(MakeDirTarget(L"传递优化缓存目录",
                                      JoinPath(SysRoot(), L"ServiceProfiles\\NetworkService\\AppData\\Local\\Microsoft\\Windows\\DeliveryOptimization\\Cache"),
                                      true));
    cats.push_back(c);

    /* 7. 崩溃转储 */
    c.id = L"crash-dumps";
    c.name = L"崩溃转储";
    c.desc = L"蓝屏与程序崩溃留下的内存镜像，可能包含内存中的敏感内容。";
    c.risk = RISK_MEDIUM; c.safe = false; c.admin = true;
    c.requiresAdmin = true;
    c.targets.clear();
    {
        CleanTarget t = MakeDirTarget(L"内存转储文件", JoinPath(SysRoot(), L"MEMORY.DMP"), true);
        t.kind = TK_FILE;
        c.targets.push_back(t);
    }
    c.targets.push_back(MakeDirTarget(L"小型转储目录", JoinPath(SysRoot(), L"Minidump"), true));
    cats.push_back(c);

    /* 8. 系统日志 */
    c.id = L"system-logs";
    c.name = L"系统日志缓存";
    c.desc = L"组件服务与更新日志，排障时才需要，可安全清理。";
    c.risk = RISK_LOW; c.safe = false; c.admin = true;   /* 体积可能很大，只放进高级模式确认 */
    c.requiresAdmin = true;
    c.targets.clear();
    {
        CleanTarget t = MakeDirTarget(L"CBS 日志", JoinPath(SysRoot(), L"Logs\\CBS"), true);
        t.kind = TK_FILEANY;
        c.targets.push_back(t);
    }
    cats.push_back(c);

    /* 9. 旧版 Windows 安装 */
    c.id = L"windows-old";
    c.name = L"旧版 Windows 安装";
    c.desc = L"系统升级后保留的上一版系统目录，删除后无法回滚到旧版本；清理时先接管权限再删，耗时较长。";
    c.risk = RISK_HIGH; c.safe = false; c.admin = true;
    c.requiresAdmin = true;
    c.targets.clear();
    {
        CleanTarget t = MakeDirTarget(L"Windows.old", JoinPath(SysRoot(), L"..\\Windows.old"), true);
        t.kind = TK_WINOLD;
        c.targets.push_back(t);
    }
    cats.push_back(c);

    /* 5. 浏览器缓存（动态展开） */
    c.id = L"browser-cache";
    c.name = L"浏览器缓存";
    c.desc = L"只清理 Cache、Code Cache、GPUCache 等缓存子目录，不会删除扩展、书签、密码或登录数据。";
    c.risk = RISK_LOW; c.safe = true; c.admin = false;
    c.requiresAdmin = false;
    c.targets.clear();
    cats.push_back(c);

    return cats;
}

/* 浏览器缓存目标：Chrome / Edge / Brave / Chromium / Opera / Firefox */
static void AppendBrowserTargets(CleanCategory &c)
{
    struct RootDef { const wchar_t *label; std::wstring dir; };
    std::vector<RootDef> roots;
    const wchar_t *cacheDirs[6] = { L"Cache", L"Code Cache", L"GPUCache", L"ShaderCache", L"GrShaderCache", L"DawnCache" };
    int i, j;

    roots.push_back({ L"Chrome", JoinPath(JoinPath(LocalDir(), L"Google"), L"Chrome\\User Data") });
    roots.push_back({ L"Edge", JoinPath(JoinPath(LocalDir(), L"Microsoft"), L"Edge\\User Data") });
    roots.push_back({ L"Brave", JoinPath(JoinPath(LocalDir(), L"BraveSoftware"), L"Brave-Browser\\User Data") });
    roots.push_back({ L"Chromium", JoinPath(LocalDir(), L"Chromium\\User Data") });
    roots.push_back({ L"360 极速浏览器", JoinPath(LocalDir(), L"360Chrome\\Chrome\\User Data") });
    roots.push_back({ L"360 安全浏览器", JoinPath(LocalDir(), L"360ChromeX\\Chrome\\User Data") });
    roots.push_back({ L"QQ 浏览器", JoinPath(JoinPath(LocalDir(), L"Tencent"), L"QQBrowser\\User Data") });
    roots.push_back({ L"Vivaldi", JoinPath(LocalDir(), L"Vivaldi\\User Data") });
    roots.push_back({ L"搜狗浏览器", JoinPath(LocalDir(), L"SogouExplorer\\User Data") });

    for (i = 0; i < (int)roots.size(); i++) {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        if (!PathIsDir(roots[i].dir)) continue;
        h = FindFirstEx(JoinPath(roots[i].dir, L"*"), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            std::wstring profile = fd.cFileName;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (profile == L"." || profile == L"..") continue;
            if (profile != L"Default" && profile != L"Guest Profile" &&
                profile.compare(0, 8, L"Profile ") != 0) continue;

            for (j = 0; j < 6; j++) {
                std::wstring dir = JoinPath(JoinPath(roots[i].dir, profile), cacheDirs[j]);
                if (!PathIsDir(dir)) continue;
                c.targets.push_back(MakeDirTarget(roots[i].label + std::wstring(L" · ") + profile +
                                                  L" · " + cacheDirs[j], dir, false));
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    /* Opera */
    {
        std::wstring opera = JoinPath(JoinPath(RoamDir(), L"Opera Software"), L"Opera Stable");
        const wchar_t *sub[4] = { L"Cache", L"Code Cache", L"GPUCache", L"ShaderCache" };
        if (PathIsDir(opera)) {
            for (j = 0; j < 4; j++) {
                std::wstring dir = JoinPath(opera, sub[j]);
                if (!PathIsDir(dir)) continue;
                c.targets.push_back(MakeDirTarget(L"Opera · " + std::wstring(sub[j]), dir, false));
            }
        }
    }

    /* Firefox */
    {
        std::wstring ff = JoinPath(JoinPath(LocalDir(), L"Mozilla"), L"Firefox\\Profiles");
        WIN32_FIND_DATAW fd;
        HANDLE h;
        if (PathIsDir(ff)) {
            h = FindFirstEx(JoinPath(ff, L"*"), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    std::wstring prof = fd.cFileName;
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                    if (prof == L"." || prof == L"..") continue;
                    {
                        const wchar_t *sub[2] = { L"cache2", L"startupCache" };
                        for (j = 0; j < 2; j++) {
                            std::wstring dir = JoinPath(JoinPath(ff, prof), sub[j]);
                            if (!PathIsDir(dir)) continue;
                            c.targets.push_back(MakeDirTarget(L"Firefox · " + prof + L" · " + sub[j], dir, false));
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    }
}

/* ------------------------------------------------------------------ 扫描 */
static void MeasureTarget(CleanTarget &t)
{
    t.exists = false;
    t.size = 0;
    t.files = 0;
    t.errors = 0;
    t.truncated = false;
    t.note.clear();

    if (t.kind == TK_RECYCLE) {
        i64 sz = 0;
        std::wstring detail;
        t.exists = true;
        if (MeasureRecycle(sz, &detail)) {
            t.size = sz;
            t.path = detail.empty() ? L"所有本地磁盘" : detail;
        } else {
            t.errors = 1;
            t.note = L"无法统计回收站占用";
            t.path = L"所有本地磁盘";
        }
        return;
    }

    if (t.kind == TK_FILE) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (t.path.empty() || !GetFileAttributesExW(FsPath(t.path).c_str(), GetFileExInfoStandard, &fad))
            return;
        t.exists = true;
        t.size = (i64)fad.nFileSizeLow + ((i64)fad.nFileSizeHigh << 32);
        t.files = 1;
        return;
    }

    /* 用户临时目录：TEMP 被改到盘根、项目目录等非常规位置时整项跳过，宁可不清理也不整棵误删 */
    if (!t.path.empty() && LowerCase(t.path) == LowerCase(UserTemp()) && !TempDirLooksSane(t.path)) {
        t.note = L"TEMP 指向非常规目录，已跳过以防误删";
        return;
    }

    if (t.path.empty() || IsProtectedPath(t.path) || !PathIsDir(t.path)) return;

    t.exists = true;
    if (t.kind == TK_FILES) {
        MeasureInfo m;
        MeasureFilesIn(t.path, L"thumbcache_", L"iconcache_", L".db", m);
        t.size = m.size; t.files = m.files; t.errors = m.errors;
    } else if (t.kind == TK_FILEANY) {
        MeasureInfo m;
        MeasureFilesIn(t.path, L"", L"", L"", m);
        t.size = m.size; t.files = m.files; t.errors = m.errors;
    } else {
        MeasureInfo m = MeasureDir(t.path);
        t.size = m.size; t.files = m.files; t.errors = m.errors; t.truncated = m.truncated;
    }
}

/* 扫描前展开动态目标（浏览器缓存按已安装的浏览器/配置展开） */
static void ExpandTargets(CleanCategory &def)
{
    if (def.id == L"browser-cache") {
        def.targets.clear();
        AppendBrowserTargets(def);
    }
    /* 排除名单：命中的目标直接摘掉，卡片体积也就不会把它们算进来 */
    if (ExcludeCount() > 0) {
        std::vector<CleanTarget> keep;
        size_t i;
        for (i = 0; i < def.targets.size(); i++)
            if (!ExcludeHit(def.targets[i].path)) keep.push_back(def.targets[i]);
        if (keep.size() != def.targets.size()) def.targets.swap(keep);
    }
}

/* 把各 target 的统计结果汇总回分类 */
static void AggregateCategory(CleanCategory &def)
{
    int i;
    i64 totalSize = 0, totalFiles = 0;
    /* 保留分类定义里的“需管理员”属性：目标不存在时也不能把系统级分类降级成普通项 */
    bool anyAdmin = def.requiresAdmin, avail = false, truncated = false;

    for (i = 0; i < (int)def.targets.size(); i++) {
        const CleanTarget &t = def.targets[i];
        if (!t.exists) continue;
        avail = true;
        totalSize += t.size;
        totalFiles += t.files;
        if (t.admin) anyAdmin = true;
        if (t.truncated) truncated = true;
    }
    def.size = totalSize;
    def.files = totalFiles;
    def.requiresAdmin = anyAdmin;
    def.available = avail;
    def.truncated = truncated;
}

/* 隐藏运行外部工具并等待结束（takeown / icacls 用），返回是否正常退出且退出码为 0 */
static bool RunHiddenWait(const std::wstring &exe, const std::wstring &args, DWORD timeoutMs)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    DWORD w, code = 1;

    if (exe.empty() || GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    buf.push_back(0);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(exe.c_str(), &buf[0], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return false;
    w = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (w == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return w == WAIT_OBJECT_0 && code == 0;
}

/* Windows.old 里大量文件属主是 TrustedInstaller，直接删会大面积失败并留下半残目录：
   先用系统自带 takeown 接管所有权、icacls 给 Administrators 完全控制，再交给 DeleteTree */
static void PrepareWinOldAcl(const std::wstring &dir)
{
    std::wstring sys = SysRoot() + L"\\System32\\";
    RunHiddenWait(sys + L"takeown.exe", L"/F \"" + dir + L"\" /A /R /D Y", 600000);
    if (g_cancelRequest) return;
    RunHiddenWait(sys + L"icacls.exe", L"\"" + dir + L"\" /grant *S-1-5-32-544:F /T /C /Q", 600000);
}

/* --------------------------------------------------------------- 干净清理 */
static void CleanOneTarget(CleanTarget &t, CleanReport &rep)
{
    if (t.admin && !g_admin) { rep.note = L"需要管理员权限，已跳过"; return; }
    if (ExcludeHit(t.path)) { rep.note = L"在排除名单中，已跳过"; return; }
    if (t.kind != TK_RECYCLE && !t.path.empty() &&
        LowerCase(t.path) == LowerCase(UserTemp()) && !TempDirLooksSane(t.path)) {
        rep.note = L"TEMP 指向非常规目录，已跳过以防误删";
        return;
    }

    if (t.kind == TK_RECYCLE) {
        i64 before = 0, after = 0;
        std::wstring err;
        MeasureRecycle(before);
        {
            bool allOk = EmptyRecycle(err);
            MeasureRecycle(after);
            /* 部分盘失败时已完成盘释放的空间照样计入，不能把它吞掉 */
            if (before > after) rep.freed += before - after;
            if (!allOk) {
                rep.failed++;
                if (rep.failures.size() < 60) rep.failures.push_back(std::make_pair(L"回收站", err));
                rep.note = L"回收站未能完全清空";
            }
        }
        return;
    }

    if (t.kind == TK_FILE) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        i64 sz;
        if (t.path.empty() || !GetFileAttributesExW(FsPath(t.path).c_str(), GetFileExInfoStandard, &fad)) {
            rep.note = L"文件不存在";
            return;
        }
        sz = (i64)fad.nFileSizeLow + ((i64)fad.nFileSizeHigh << 32);
        SetFileAttributesW(FsPath(t.path).c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(FsPath(t.path).c_str())) { rep.freed += sz; rep.files++; }
        else {
            rep.failed++;
            if (rep.failures.size() < 60) rep.failures.push_back(std::make_pair(t.path, L"文件被占用或无权限"));
        }
        return;
    }

    if (!PathIsDir(t.path) || IsProtectedPath(t.path)) { rep.note = L"目录不存在"; return; }

    if (t.kind == TK_WINOLD) {
        if (!g_admin) { rep.note = L"需要管理员权限，已跳过"; return; }
        PrepareWinOldAcl(t.path);
        if (g_cancelRequest) { rep.note = L"已取消，未清理完"; return; }
        DeleteTree(t.path, rep, rep.failures);
        if (rep.failed > 0 && rep.note.empty())
            rep.note = L"部分文件被占用或无权限，可改用系统「磁盘清理」处理 Windows.old";
        return;
    }

    if (t.kind == TK_FILES || t.kind == TK_FILEANY) {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        bool filter = (t.kind == TK_FILES);

        h = FindFirstEx(JoinPath(t.path, L"*"), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            rep.failed++;
            if (rep.failures.size() < 60) rep.failures.push_back(std::make_pair(t.path, L"没有访问权限"));
            return;
        }
        do {
            std::wstring name = fd.cFileName, lower;
            std::wstring full;
            if (g_cancelRequest) break;
            if (name == L"." || name == L"..") continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

            if (filter) {
                lower = LowerCase(name);
                bool hit = (lower.compare(0, 11, L"thumbcache_") == 0 ||
                            lower.compare(0, 10, L"iconcache_") == 0);
                if (!hit) continue;
                if (lower.size() < 3 || lower.compare(lower.size() - 3, 3, L".db") != 0) continue;
            }

            full = JoinPath(t.path, name);
            if (ExcludeHit(full)) continue;     /* 排除名单命中的单个文件保留 */
            {
                i64 sz = (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
                SetFileAttributesW(FsPath(full).c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(FsPath(full).c_str())) { rep.freed += sz; rep.files++; }
                else {
                    rep.failed++;
                    if (rep.failures.size() < 60)
                        rep.failures.push_back(std::make_pair(full, L"文件被占用或无权限"));
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return;
    }

    DeleteTree(t.path, rep, rep.failures);
    if (rep.failed > 0 && rep.note.empty()) rep.note = L"部分文件被占用或无权限，已跳过（重启后可再试）";
}

/* ---------------------------------------------------------- 指定清除：映射 */
struct MapEntry {
    std::wstring display, desc, category, type, reason;
    int advice;
    std::wstring risk;
    bool mapped;
    MapEntry() : advice(ADV_CAUTION), mapped(false) {}
};

struct DirMap {
    std::map<std::wstring, MapEntry> entries[4];
    std::map<std::wstring, std::wstring> protectedNames;
    std::wstring file;
};

static int ScopeSlot(const std::wstring &scope)
{
    if (scope == L"home") return 0;
    if (scope == L"appdata-local") return 1;
    if (scope == L"appdata-locallow") return 2;
    if (scope == L"appdata-roaming") return 3;
    return -1;
}

/* --------------------------------------------------------------- JSON 解析 */
struct JVal {
    enum { NUL, BOOL_, NUM, STR, ARR, OBJ } type;
    bool b;
    double n;
    std::wstring s;
    std::vector<JVal> arr;
    std::vector<std::pair<std::wstring, JVal> > obj;
    JVal() : type(NUL), b(false), n(0) {}

    const JVal *Get(const std::wstring &key) const
    {
        for (size_t i = 0; i < obj.size(); i++)
            if (obj[i].first == key) return &obj[i].second;
        return NULL;
    }
};

static void JsonWs(const std::wstring &t, size_t &i)
{
    while (i < t.size() && (t[i] == L' ' || t[i] == L'\t' || t[i] == L'\r' || t[i] == L'\n')) i++;
}

static bool JsonString(const std::wstring &t, size_t &i, std::wstring &out)
{
    out.clear();
    if (i >= t.size() || t[i] != L'"') return false;
    i++;
    while (i < t.size()) {
        wchar_t c = t[i++];
        if (c == L'"') return true;
        if (c == L'\\' && i < t.size()) {
            wchar_t e = t[i++];
            switch (e) {
            case L'"': out.push_back(L'"'); break;
            case L'\\': out.push_back(L'\\'); break;
            case L'/': out.push_back(L'/'); break;
            case L'b': out.push_back(L'\b'); break;
            case L'f': out.push_back(L'\f'); break;
            case L'n': out.push_back(L'\n'); break;
            case L'r': out.push_back(L'\r'); break;
            case L't': out.push_back(L'\t'); break;
            case L'u': {
                wchar_t code[5] = {0, 0, 0, 0, 0};
                int k;
                for (k = 0; k < 4 && i < t.size(); k++) code[k] = t[i++];
                out.push_back((wchar_t)wcstol(code, NULL, 16));
                break;
            }
            default: out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

static bool JsonValue(const std::wstring &t, size_t &i, JVal &v, int depth)
{
    if (depth > 40) return false;
    JsonWs(t, i);
    if (i >= t.size()) return false;
    wchar_t c = t[i];
    if (c == L'{') {
        v.type = JVal::OBJ;
        i++;
        JsonWs(t, i);
        if (i < t.size() && t[i] == L'}') { i++; return true; }
        while (i < t.size()) {
            std::wstring key;
            JVal child;
            JsonWs(t, i);
            if (!JsonString(t, i, key)) return false;
            JsonWs(t, i);
            if (i >= t.size() || t[i] != L':') return false;
            i++;
            if (!JsonValue(t, i, child, depth + 1)) return false;
            v.obj.push_back(std::make_pair(key, child));
            JsonWs(t, i);
            if (i < t.size() && t[i] == L',') { i++; continue; }
            if (i < t.size() && t[i] == L'}') { i++; return true; }
            return false;
        }
        return false;
    }
    if (c == L'[') {
        v.type = JVal::ARR;
        i++;
        JsonWs(t, i);
        if (i < t.size() && t[i] == L']') { i++; return true; }
        while (i < t.size()) {
            JVal child;
            if (!JsonValue(t, i, child, depth + 1)) return false;
            v.arr.push_back(child);
            JsonWs(t, i);
            if (i < t.size() && t[i] == L',') { i++; continue; }
            if (i < t.size() && t[i] == L']') { i++; return true; }
            return false;
        }
        return false;
    }
    if (c == L'"') {
        v.type = JVal::STR;
        return JsonString(t, i, v.s);
    }
    if (t.compare(i, 4, L"true") == 0)  { v.type = JVal::BOOL_; v.b = true;  i += 4; return true; }
    if (t.compare(i, 5, L"false") == 0) { v.type = JVal::BOOL_; v.b = false; i += 5; return true; }
    if (t.compare(i, 4, L"null") == 0)  { v.type = JVal::NUL; i += 4; return true; }
    {
        size_t start = i;
        if (t[i] == L'-') i++;
        while (i < t.size() && ((t[i] >= L'0' && t[i] <= L'9') || t[i] == L'.' || t[i] == L'e' || t[i] == L'E' || t[i] == L'+' || t[i] == L'-')) i++;
        if (start == i) return false;
        v.type = JVal::NUM;
        v.n = wcstod(t.substr(start, i - start).c_str(), NULL);
        return true;
    }
}

static bool ReadFileUtf8(const std::wstring &path, std::wstring &out)
{
    /* 共享读写删：编辑器/记事本正打开文件保存时也能读到，不会因为独占而失败 */
    HANDLE h = CreateFileW(FsPath(path).c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    std::string bytes;
    bool ok = true;
    out.clear();
    if (h == INVALID_HANDLE_VALUE) return false;
    {
        char buf[8192];
        DWORD got = 0;
        for (;;) {
            BOOL r = ReadFile(h, buf, sizeof(buf), &got, NULL);
            if (!r) { ok = false; break; }          /* 读失败不能把半截内容当完整文件 */
            if (got == 0) break;
            bytes.append(buf, got);
        }
    }
    CloseHandle(h);
    if (!ok) return false;
    if (bytes.size() >= 3 && (BYTE)bytes[0] == 0xEF && (BYTE)bytes[1] == 0xBB && (BYTE)bytes[2] == 0xBF)
        bytes.erase(0, 3);
    {
        int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.c_str(), (int)bytes.size(), NULL, 0);
        if (need <= 0 && !bytes.empty()) {
            /* 不是合法 UTF-8（比如被另存成 ANSI/GBK）：退回系统代码页再试，别静默变成空文本让名单/映射整体失效 */
            need = MultiByteToWideChar(CP_ACP, 0, bytes.c_str(), (int)bytes.size(), NULL, 0);
            out.resize(need > 0 ? need : 0);
            if (need > 0) MultiByteToWideChar(CP_ACP, 0, bytes.c_str(), (int)bytes.size(), out.data(), need);
            return true;
        }
        out.resize(need > 0 ? need : 0);
        if (need > 0)
            MultiByteToWideChar(CP_UTF8, 0, bytes.c_str(), (int)bytes.size(), out.data(), need);
    }
    return true;
}

/* ------------------------------------------------------------ 排除名单
   %LOCALAPPDATA%\CleanerNative\exclude.txt，一行一个路径，# 开头是注释。
   命中前缀的目录：指定清除列表置灰、扫描与清理一律跳过。 */
static CRITICAL_SECTION g_exclLock;
static INIT_ONCE g_exclOnce = INIT_ONCE_STATIC_INIT;
static std::vector<std::wstring> g_exclList;
static std::wstring g_exclStamp;
static DWORD g_exclLastTick = 0;

static BOOL CALLBACK ExclInit(PINIT_ONCE, PVOID, PVOID *)
{
    InitializeCriticalSection(&g_exclLock);
    return TRUE;
}

std::wstring ExcludeFile(void)
{
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    std::wstring dir;
    if (n == 0 || n >= MAX_PATH * 2) return std::wstring();
    dir = std::wstring(buf) + L"\\CleanerNative";
    CreateDirectoryW(dir.c_str(), NULL);
    return dir + L"\\exclude.txt";
}

void ExcludeEnsureFile(void)
{
    std::wstring f = ExcludeFile();
    WIN32_FILE_ATTRIBUTE_DATA fad;
    HANDLE h;
    DWORD wrote = 0;

    if (f.empty()) return;
    if (GetFileAttributesExW(FsPath(f).c_str(), GetFileExInfoStandard, &fad)) return;

    /* 模板故意只用 ASCII 注释，避免不同编辑器的编码问题 */
    static const char tplAscii[] =
        "# QingXia exclude list - one path per line, lines starting with # are comments.\r\n"
        "# Any directory under these paths is greyed out in the target page and is never cleaned.\r\n"
        "# Example:\r\n"
        "# E:\\projects\r\n"
        "# C:\\Users\\Administrator\\.gradle\r\n";
    h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, tplAscii, (DWORD)strlen(tplAscii), &wrote, NULL);
    CloseHandle(h);
}

/* 调用前必须已持有 g_exclLock */
static void ExcludeRefresh(void)
{
    std::wstring f = ExcludeFile();
    WIN32_FILE_ATTRIBUTE_DATA fad;
    std::wstring stamp;
    DWORD now = GetTickCount();

    /* 逐文件判排除时每次都去 stat 太贵：400ms 内复用上次读取结果，
       用户改完 exclude.txt 最多 0.4 秒后生效 */
    if (g_exclLastTick && (DWORD)(now - g_exclLastTick) < 400u) return;
    g_exclLastTick = now;

    if (f.empty() || !GetFileAttributesExW(FsPath(f).c_str(), GetFileExInfoStandard, &fad)) {
        g_exclList.clear();
        g_exclStamp.clear();
        return;
    }
    stamp = std::to_wstring((i64)fad.ftLastWriteTime.dwLowDateTime) + L"/" +
            std::to_wstring((i64)fad.ftLastWriteTime.dwHighDateTime) + L"/" +
            std::to_wstring((i64)fad.nFileSizeLow);
    if (stamp == g_exclStamp) return;
    {
        /* 先解析到临时列表，读成功才替换现有名单；
           编辑器保存瞬间（文件被截空）或读取失败时保留上一次有效的排除项，绝不清空 */
        std::vector<std::wstring> tmpList;
        std::wstring text;
        size_t start = 0, len;
        if (!ReadFileUtf8(f, text)) return;

        while (start < text.size()) {
            size_t nl = text.find(L'\n', start);
            if (nl == std::wstring::npos) nl = text.size();
            len = nl - start;
            std::wstring line = text.substr(start, len);
            start = nl + 1;

            /* 去首尾空白与引号 */
            while (!line.empty() && (line[0] == L' ' || line[0] == L'\t' ||
                                     line[0] == L'\r' || line[0] == L'"')) line.erase(0, 1);
            while (!line.empty() && (line[line.size() - 1] == L' ' || line[line.size() - 1] == L'\t' ||
                                     line[line.size() - 1] == L'\r' || line[line.size() - 1] == L'"'))
                line.erase(line.size() - 1);
            if (line.empty() || line[0] == L'#') continue;
            if (line.size() < 3 || line[1] != L':') continue;      /* 只认绝对路径 */

            line = LowerCase(line);
            while (!line.empty() && line[line.size() - 1] == L'\\' && line.size() > 3)
                line.erase(line.size() - 1);
            tmpList.push_back(line);
        }
        g_exclList.swap(tmpList);
        g_exclStamp = stamp;
    }
}

static int ExcludeHitLocked(const std::wstring &path)
{
    size_t i;
    std::wstring low;
    if (path.empty() || g_exclList.empty()) return 0;
    low = LowerCase(path);
    for (i = 0; i < g_exclList.size(); i++) {
        const std::wstring &p = g_exclList[i];
        if (low.size() < p.size()) continue;
        if (low.compare(0, p.size(), p) != 0) continue;
        /* 前缀必须落在目录边界上，避免 C:\abc 命中 C:\abcd */
        if (low.size() == p.size() || low[p.size()] == L'\\' || p[p.size() - 1] == L'\\') return 1;
    }
    return 0;
}

bool ExcludeHit(const std::wstring &path)
{
    int hit;
    if (path.empty()) return false;
    InitOnceExecuteOnce(&g_exclOnce, ExclInit, NULL, NULL);
    EnterCriticalSection(&g_exclLock);
    ExcludeRefresh();
    hit = ExcludeHitLocked(path);
    LeaveCriticalSection(&g_exclLock);
    return hit != 0;
}

int ExcludeCount(void)
{
    int n;
    InitOnceExecuteOnce(&g_exclOnce, ExclInit, NULL, NULL);
    EnterCriticalSection(&g_exclLock);
    ExcludeRefresh();
    n = (int)g_exclList.size();
    LeaveCriticalSection(&g_exclLock);
    return n;
}

static std::wstring DirMapPath(void)
{    /* 优先用原生版自带的 data 目录，其次退回原 Electron 工程的数据 */
    static const wchar_t *cands[] = {
        L"data\\dir-map.json",
        L"..\\data\\dir-map.json",
        L"dir-map.json"
    };
    wchar_t exePath[MAX_PATH * 2] = {0};
    std::wstring dir;
    size_t i;
    GetModuleFileNameW(NULL, exePath, MAX_PATH * 2);
    dir = exePath;
    i = dir.find_last_of(L'\\');
    if (i != std::wstring::npos) dir = dir.substr(0, i);

    for (i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        /* 相对路径里带 .. 时手工拼一次 */
        std::wstring p = cands[i];
        if (p.compare(0, 2, L"..") == 0) {
            std::wstring base = dir;
            size_t up = base.find_last_of(L'\\');
            if (up != std::wstring::npos) base = base.substr(0, up);
            p = JoinPath(base, p.substr(3));
        } else {
            p = JoinPath(dir, p);
        }
        if (PathExists(p)) return p;
    }
    return JoinPath(dir, L"data\\dir-map.json");
}

static MapEntry ParseMapEntry(const JVal &meta, const std::wstring &name)
{
    MapEntry me;
    me.mapped = true;
    if (meta.type == JVal::OBJ) {
        const JVal *v;
        if ((v = meta.Get(L"name")) && v->type == JVal::STR) me.display = v->s;
        if ((v = meta.Get(L"description")) && v->type == JVal::STR) me.desc = v->s;
        if ((v = meta.Get(L"category")) && v->type == JVal::STR) me.category = v->s;
        if ((v = meta.Get(L"type")) && v->type == JVal::STR) me.type = v->s;
        if ((v = meta.Get(L"reason")) && v->type == JVal::STR) me.reason = v->s;
        if ((v = meta.Get(L"risk")) && v->type == JVal::STR) me.risk = v->s;
        if ((v = meta.Get(L"advice")) && v->type == JVal::STR) {
            if (v->s == L"safe") me.advice = ADV_SAFE;
            else if (v->s == L"avoid") me.advice = ADV_AVOID;
            else me.advice = ADV_CAUTION;
        }
    }
    if (me.display.empty()) me.display = name;
    return me;
}

/* 成功解析返回 true；读不到或 JSON 损坏返回 false（调用方据此保留上一份有效映射） */
static bool LoadDirMapRaw(DirMap &map, const std::wstring &file)
{
    JVal root;
    std::wstring text;
    map.file = file;
    if (!ReadFileUtf8(file, text)) return false;
    {
        size_t i = 0;
        if (!JsonValue(text, i, root, 0) || root.type != JVal::OBJ) return false;
    }
    {
        const JVal *entries = root.Get(L"entries");
        if (entries && entries->type == JVal::OBJ) {
            /* 新结构：entries[scope][name] = {...}；旧结构（扁平、直接挂 home 条目）也兼容 */
            bool scoped = false;
            for (size_t s = 0; s < entries->obj.size(); s++) {
                if (ScopeSlot(entries->obj[s].first) >= 0 && entries->obj[s].second.type == JVal::OBJ) {
                    scoped = true;
                    break;
                }
            }
            if (scoped) {
                for (size_t s = 0; s < entries->obj.size(); s++) {
                    int slot = ScopeSlot(entries->obj[s].first);
                    const JVal &scopeObj = entries->obj[s].second;
                    if (slot < 0 || scopeObj.type != JVal::OBJ) continue;
                    for (size_t e = 0; e < scopeObj.obj.size(); e++)
                        map.entries[slot][scopeObj.obj[e].first] =
                            ParseMapEntry(scopeObj.obj[e].second, scopeObj.obj[e].first);
                }
            } else {
                /* 旧结构兜底：原代码的 if (!entries) 分支永远进不去，是死代码，这里改正 */
                for (size_t e = 0; e < entries->obj.size(); e++)
                    map.entries[0][entries->obj[e].first] =
                        ParseMapEntry(entries->obj[e].second, entries->obj[e].first);
            }
        }
    }
    {
        const JVal *prot = root.Get(L"protected");
        if (prot && prot->type == JVal::OBJ) {
            for (size_t i = 0; i < prot->obj.size(); i++) {
                const JVal &v = prot->obj[i].second;
                map.protectedNames[LowerCase(prot->obj[i].first)] =
                    (v.type == JVal::STR) ? v.s : L"受保护目录，禁止清理";
            }
        }
    }
    return true;
}

/* 映射表进程内缓存：文件没变就不重复解析（136 KB JSON 解析一次约几十毫秒） */
static INIT_ONCE      g_mapOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_mapCs;
static DirMap         g_mapCache;
static bool           g_mapLoaded = false;
static std::wstring   g_mapFile;
static FILETIME       g_mapTime;

static BOOL CALLBACK MapInitOnce(PINIT_ONCE, PVOID, PVOID *)
{
    InitializeCriticalSection(&g_mapCs);
    return TRUE;
}

static void LoadDirMap(DirMap &map)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    std::wstring file;
    BOOL fresh = FALSE;

    InitOnceExecuteOnce(&g_mapOnce, MapInitOnce, NULL, NULL);
    file = DirMapPath();
    EnterCriticalSection(&g_mapCs);
    if (g_mapLoaded && file == g_mapFile) {
        if (GetFileAttributesExW(FsPath(file).c_str(), GetFileExInfoStandard, &fad))
            fresh = (fad.ftLastWriteTime.dwLowDateTime == g_mapTime.dwLowDateTime &&
                     fad.ftLastWriteTime.dwHighDateTime == g_mapTime.dwHighDateTime) ? TRUE : FALSE;
        else
            fresh = TRUE;    /* 文件读不到但之前成功加载过，沿用缓存 */
    }
    if (!fresh) {
        DirMap tmp;
        if (LoadDirMapRaw(tmp, file)) {
            g_mapCache = tmp;
            g_mapLoaded = true;
            g_mapFile = file;
            ZeroMemory(&g_mapTime, sizeof(g_mapTime));
            if (GetFileAttributesExW(FsPath(file).c_str(), GetFileExInfoStandard, &fad))
                g_mapTime = fad.ftLastWriteTime;
        } else if (!g_mapLoaded) {
            /* 从未成功加载过：先拿空表顶着，但不记时间戳，下次调用继续重试，文件修好自动恢复；
               已有旧缓存时保留旧缓存，不被坏文件/半截文件清空 */
            g_mapCache = tmp;
            g_mapFile = file;
        }
    }
    map = g_mapCache;
    LeaveCriticalSection(&g_mapCs);
}

static std::map<std::wstring, std::wstring> BuildProtectedNameMap(const DirMap &map)
{
    std::map<std::wstring, std::wstring> out = map.protectedNames;
    struct { int csidl; } known[] = {
        { CSIDL_PERSONAL }, { CSIDL_DESKTOPDIRECTORY }, { CSIDL_DOWNLOADS }, { CSIDL_MYPICTURES }
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        wchar_t buf[MAX_PATH * 2] = {0};
        if (SHGetFolderPathW(NULL, known[i].csidl, NULL, 0, buf) == S_OK)
            out[LowerCase(BaseName(buf))] = L"个人文件夹，禁止清理";
    }
    out[L"appdata"] = L"系统应用数据目录，禁止清理";

    /* 兜底：即使映射表缺失，这些名字也一律不动 */
    {
        const wchar_t *fixedNames[] = {
            L"downloads", L"documents", L"desktop", L"pictures", L"videos", L"music",
            L"saved games", L"favorites", L"links", L"contacts", L"searches",
            L"下载", L"文档", L"桌面", L"图片", L"视频", L"音乐", L"收藏夹"
        };
        for (size_t i = 0; i < sizeof(fixedNames) / sizeof(fixedNames[0]); i++)
            if (out.find(fixedNames[i]) == out.end())
                out[fixedNames[i]] = L"个人文件夹，禁止清理";
    }
    return out;
}

static std::wstring FileTimeText(const FILETIME &ft)
{
    FILETIME lt;
    SYSTEMTIME st;
    wchar_t buf[64];
    if (!FileTimeToLocalFileTime(&ft, &lt)) return L"—";
    if (!FileTimeToSystemTime(&lt, &st)) return L"—";
    swprintf(buf, 64, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

/* ------------------------------------------------------ 指定清除：扫描实现 */
static std::wstring ScopeDir(const std::wstring &scope)
{
    if (scope == L"home") return HomeDir();
    if (scope == L"appdata-local") return JoinPath(HomeDir(), L"AppData\\Local");
    if (scope == L"appdata-locallow") return JoinPath(HomeDir(), L"AppData\\LocalLow");
    if (scope == L"appdata-roaming") return JoinPath(HomeDir(), L"AppData\\Roaming");
    return L"";
}

static std::wstring ScopeLabel(const std::wstring &scope)
{
    if (scope == L"home") return L"主目录";
    if (scope == L"appdata-local") return L"AppData\\Local";
    if (scope == L"appdata-locallow") return L"AppData\\LocalLow";
    if (scope == L"appdata-roaming") return L"AppData\\Roaming";
    return scope;
}

static void PostProgress(HWND hwnd, int kind, int percent, const std::wstring &text)
{
    ProgressMsg *m;
    if (!hwnd || !IsWindow(hwnd)) return;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    m = new ProgressMsg();
    m->kind = kind;
    m->percent = percent;
    m->text = text;
    PostMessageW(hwnd, WM_APP_PROGRESS, 0, (LPARAM)m);
}

struct ScanCtx { HWND hwnd; std::vector<int> ids; };

struct ScanItem { int cat, tgt; };

struct ScanJob {
    std::vector<CleanCategory> *defs;
    std::vector<ScanItem> *items;
    LONG *cursor, *done;
    HWND hwnd;
    int total;
};

/* 进度节流：所有统计线程共用一个时间戳，避免每统计一个目录就全窗重绘一次 */
static volatile LONG g_progTick = 0;

static bool ProgressDue(int ms)
{
    DWORD now = (DWORD)GetTickCount();
    LONG prev = g_progTick;
    if ((DWORD)(now - (DWORD)prev) < (DWORD)ms) return false;
    return InterlockedCompareExchange(&g_progTick, (LONG)now, prev) == prev;
}

static unsigned __stdcall ScanWorker(void *param)
{
    ScanJob *job = (ScanJob *)param;
    int i;

    while ((i = (int)InterlockedIncrement(job->cursor) - 1) < job->total) {
        ScanItem it;
        LONG d;
        if (g_cancelRequest) break;
        it = (*job->items)[i];
        /* 每个 target 是独立对象，多线程写不同下标不会打架 */
        MeasureTarget((*job->defs)[it.cat].targets[it.tgt]);
        d = InterlockedIncrement(job->done);
        if (ProgressDue(120))
            PostProgress(job->hwnd, 0, (int)((double)d * 100.0 / (double)job->total),
                         L"正在统计：" + (*job->defs)[it.cat].name);
    }
    return 0;
}

static unsigned __stdcall ScanThread(void *param)
{
    ScanCtx *ctx = (ScanCtx *)param;
    ScanPack *pack = new ScanPack();
    std::vector<CleanCategory> defs = BuildCatalog();
    std::vector<ScanItem> items;
    std::vector<int> ids;
    bool subset = !ctx->ids.empty();
    int i, t;

    g_scanStartTick = GetTickCount();
    for (i = 0; i < (int)defs.size(); i++) {
        bool want = !subset;
        if (subset) {
            for (size_t k = 0; k < ctx->ids.size(); k++)
                if (ctx->ids[k] == i) { want = true; break; }
        }
        if (!want) continue;
        ExpandTargets(defs[i]);
        if (subset) ids.push_back(i);
        for (size_t k = 0; k < defs[i].targets.size(); k++) {
            ScanItem it;
            it.cat = i;
            it.tgt = (int)k;
            items.push_back(it);
        }
    }

    if (!items.empty()) {
        LONG cursor = 0, done = 0;
        ScanJob job;
        HANDLE hs[4];
        int made = 0, nt = (int)items.size();

        job.defs = &defs;
        job.items = &items;
        job.cursor = &cursor;
        job.done = &done;
        job.hwnd = ctx->hwnd;
        job.total = nt;
        if (nt > 4) nt = 4;
        for (t = 0; t < nt; t++) {
            HANDLE h = (HANDLE)_beginthreadex(NULL, 0, ScanWorker, &job, 0, NULL);
            if (h) hs[made++] = h;
        }
        if (made == 0) ScanWorker(&job);
        for (t = 0; t < made; t++) {
            WaitForSingleObject(hs[t], INFINITE);
            CloseHandle(hs[t]);
        }
    }

    for (i = 0; i < (int)defs.size(); i++) {
        if (subset) {
            bool want = false;
            for (size_t k = 0; k < ids.size(); k++) if (ids[k] == i) { want = true; break; }
            if (!want) continue;
        }
        AggregateCategory(defs[i]);
        pack->cats.push_back(defs[i]);
    }
    pack->ids = ids;
    pack->scannedAt = CurrentTimeTag();
    PostProgress(ctx->hwnd, 0, 100, g_cancelRequest ? L"扫描已取消" : L"扫描完成");
    PostMessageW(ctx->hwnd, WM_APP_SCANDONE, 0, (LPARAM)pack);
    delete ctx;
    return 0;
}

/* ---- 清理 Windows 更新缓存前临时停 Windows Update 服务，清完再拉起 ---- */
static bool StopServiceForCleanup(const wchar_t *name, bool *wasRunning)
{
    SC_HANDLE scm, svc;
    SERVICE_STATUS ss;
    bool stopped = false;

    *wasRunning = false;
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;
    svc = OpenServiceW(scm, name, SERVICE_QUERY_STATUS | SERVICE_STOP | SERVICE_START);
    if (svc) {
        ZeroMemory(&ss, sizeof(ss));
        if (QueryServiceStatus(svc, &ss)) {
            if (ss.dwCurrentState == SERVICE_RUNNING || ss.dwCurrentState == SERVICE_START_PENDING) {
                *wasRunning = true;
                if (ss.dwCurrentState == SERVICE_RUNNING)
                    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
                for (int i = 0; i < 80; i++) {          /* 最多等 8 秒 */
                    Sleep(100);
                    ZeroMemory(&ss, sizeof(ss));
                    if (!QueryServiceStatus(svc, &ss)) break;
                    if (ss.dwCurrentState == SERVICE_STOPPED) { stopped = true; break; }
                }
            } else {
                stopped = true;
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return stopped;
}

static void RestoreServiceAfterCleanup(const wchar_t *name, bool wasRunning)
{
    SC_HANDLE scm, svc;
    if (!wasRunning) return;
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return;
    svc = OpenServiceW(scm, name, SERVICE_START);
    if (svc) { StartServiceW(svc, 0, NULL); CloseServiceHandle(svc); }
    CloseServiceHandle(scm);
}

struct CleanCtx {
    HWND hwnd;
    std::vector<int> ids;
};

static unsigned __stdcall CleanThread(void *param)
{
    CleanCtx *ctx = (CleanCtx *)param;
    CleanPack *pack = new CleanPack();
    std::vector<CleanCategory> defs = BuildCatalog();
    int i, k;

    /* 清理会改动磁盘，测量缓存全部作废，后面局部重测拿的是真数据 */
    DropMeasureCache(L"");

    for (k = 0; k < (int)ctx->ids.size(); k++) {
        int idx = ctx->ids[k];
        if (idx < 0 || idx >= (int)defs.size()) continue;
        CleanCategory def = defs[idx];
        if (g_cancelRequest) break;

        PostProgress(ctx->hwnd, 1, (int)((float)k / (float)ctx->ids.size() * 100.0f),
                     L"正在清理：" + def.name + L"（" + std::to_wstring(k + 1) + L"/" +
                     std::to_wstring(ctx->ids.size()) + L"）");

        ExpandTargets(def);

        CleanReport rep;
        rep.name = def.name;
        rep.freed = 0;
        rep.files = 0;
        rep.failed = 0;

        {
            bool wuWasRunning = false, wuStopped = false;
            if (def.id == L"windows-update" && g_admin)
                wuStopped = StopServiceForCleanup(L"wuauserv", &wuWasRunning);

            for (i = 0; i < (int)def.targets.size(); i++) {
                CleanReport one;
                if (g_cancelRequest) break;
                one.name = def.targets[i].label;
                one.freed = 0; one.files = 0; one.failed = 0;
                CleanOneTarget(def.targets[i], one);
                rep.freed += one.freed;
                rep.files += one.files;
                rep.failed += one.failed;
                if (!one.note.empty()) {
                    if (!rep.note.empty()) rep.note += L"；";
                    rep.note += one.name + L"：" + one.note;
                }
                for (size_t f = 0; f < one.failures.size() && rep.failures.size() < 60; f++)
                    rep.failures.push_back(one.failures[f]);
            }

            if (wuStopped) RestoreServiceAfterCleanup(L"wuauserv", wuWasRunning);
        }

        pack->result.freed += rep.freed;
        pack->result.files += rep.files;
        pack->result.failed += rep.failed;
        pack->result.reports.push_back(rep);
    }
    pack->result.cleanedAt = CurrentTimeTag();
    pack->ids = ctx->ids;
    PostProgress(ctx->hwnd, 1, 100, g_cancelRequest ? L"清理已取消" : L"清理完成");
    PostMessageW(ctx->hwnd, WM_APP_CLEANDONE, 0, (LPARAM)pack);
    delete ctx;
    return 0;
}

struct TargetCtx { HWND hwnd; };

/* 目录大小统计是多线程的：一个目录一棵树，彼此独立，4 路并行大约快 3 倍 */
struct MeasureJob {
    std::vector<DirEntry> *list;
    std::wstring base, label;
    HWND hwnd;
    int  slotBase, total;
    LONG *cursor, *done;
};

static unsigned __stdcall MeasureWorker(void *param)
{
    MeasureJob *job = (MeasureJob *)param;
    int i;
    while ((i = (int)InterlockedIncrement(job->cursor) - 1) < job->total) {
        DirEntry &e = (*job->list)[i];
        if (g_cancelRequest) break;
        if (e.blocked) {
            e.size = 0;
            e.files = 0;
            e.sized = false;
        } else {
            MeasureInfo mi = MeasureDir(JoinPath(job->base, e.name));
            e.size = mi.size;
            e.files = mi.files;
            e.errors = mi.errors;
            e.truncated = mi.truncated;
            e.sized = true;
        }
        {
            LONG d = InterlockedIncrement(job->done);
            if (ProgressDue(120) || d == job->total)
                PostProgress(job->hwnd, 2, job->slotBase + (int)((double)d * 25.0 / (double)job->total),
                             job->label + L" 已识别 " + std::to_wstring(d) + L"/" +
                             std::to_wstring(job->total) + L"：" + e.name);
        }
    }
    return 0;
}


static unsigned __stdcall TargetThread(void *param)
{
    TargetCtx *ctx = (TargetCtx *)param;
    TargetPack *pack = new TargetPack();
    DirMap map;
    std::map<std::wstring, std::wstring> protNames;
    const wchar_t *scopes[4] = { L"home", L"appdata-local", L"appdata-locallow", L"appdata-roaming" };
    int s;

    LoadDirMap(map);
    protNames = BuildProtectedNameMap(map);
    pack->baseDir = HomeDir();
    pack->mapFile = map.file;
    pack->totalDirs = 0;

    for (s = 0; s < 4; s++) {
        DirRoot root;
        std::wstring scope = scopes[s];
        std::wstring base = ScopeDir(scope);
        bool measure = true;
        WIN32_FIND_DATAW fd;
        HANDLE h;

        root.scope = scope;
        root.label = ScopeLabel(scope);
        root.dir = base;
        root.measured = measure;

        if (!PathIsDir(base)) {
            root.error = L"无法读取 " + base;
            pack->roots.push_back(root);
            continue;
        }

        PostProgress(ctx->hwnd, 2, s * 25 + 1,
                     scope == L"home" ? L"正在统计主目录下目录大小…"
                                      : L"正在读取 " + root.label + L" 下子目录…");

        h = FindFirstEx(JoinPath(base, L"*"), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            root.error = L"无法读取 " + base;
            pack->roots.push_back(root);
            continue;
        }

        std::vector<DirEntry> list;
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

            DirEntry e;
            e.name = name;
            e.sized = false;
            e.size = 0;
            e.files = 0;
            e.errors = 0;
            e.truncated = false;
            e.mtime = FileTimeText(fd.ftLastWriteTime);
            {
                const MapEntry *meta = NULL;
                int slot = ScopeSlot(scope);
                std::map<std::wstring, MapEntry> &m = map.entries[slot >= 0 ? slot : 0];
                std::map<std::wstring, MapEntry>::iterator it = m.find(name);
                if (it != m.end()) meta = &it->second;

                e.mapped = meta != NULL;
                e.displayName = meta ? meta->display : name;
                e.description = meta ? meta->desc : L"";
                e.category = meta ? meta->category : L"";
                e.type = meta ? meta->type : L"";
                e.reason = meta ? meta->reason : L"";
                e.advice = meta ? meta->advice : ADV_CAUTION;

                std::wstring lowerName = LowerCase(name);
                if (protNames.find(lowerName) != protNames.end() ||
                    lowerName.compare(0, 7, L"onedrive") == 0) {
                    e.risk = RK_PROTECTED;
                    e.reason = protNames.count(lowerName) ? protNames[lowerName] : L"受保护目录，禁止清理";
                    e.description = e.reason;
                } else if (!meta) {
                    e.risk = RK_UNMAPPED;
                } else if (meta->risk == L"sensitive") {
                    e.risk = RK_SENSITIVE;
                } else if (meta->risk == L"caution") {
                    e.risk = RK_CAUTION;
                } else {
                    e.risk = RK_NORMAL;
                }
                if (meta && meta->category == L"聚合目录" && meta->advice != ADV_SAFE) {
                    /* 聚合/系统目录（如 Roaming\Microsoft、Local\Google、Roaming\Tencent）里面混着配置与登录数据，
                       不允许整目录移走，只能自行进里面挑缓存子目录处理 */
                    e.advice = ADV_AVOID;
                    if (e.reason.empty()) e.reason = L"聚合/系统目录，可能含配置与登录数据，禁止整目录清理";
                }
                e.blocked = (e.risk == RK_PROTECTED || e.risk == RK_SENSITIVE || e.advice == ADV_AVOID);
                if (e.risk == RK_PROTECTED) e.blocked = true;
            }
            /* 用户自己的排除名单：直接置灰并说明，免得每次都要手动跳过 */
            if (ExcludeHit(JoinPath(base, name))) {
                e.blocked = true;
                e.risk = RK_PROTECTED;
                e.reason = L"在排除名单中，不会被清理";
                e.description = L"这条目录写在 exclude.txt 里，扫描与清理都会跳过。";
            }
            list.push_back(e);
            pack->totalDirs++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);

        /* 根目录下逐个统计大小（4 路并行，按条回传进度） */
        if (measure && !list.empty()) {
            LONG cursor = 0, done = 0;
            MeasureJob job;
            HANDLE hs[4];
            int made = 0, nt, t;

            job.list = &list;
            job.base = base;
            job.label = root.label;
            job.hwnd = ctx->hwnd;
            job.slotBase = s * 25;
            job.total = (int)list.size();
            job.cursor = &cursor;
            job.done = &done;

            nt = (int)list.size();
            if (nt > 4) nt = 4;
            for (t = 0; t < nt; t++) {
                HANDLE h = (HANDLE)_beginthreadex(NULL, 0, MeasureWorker, &job, 0, NULL);
                if (h) hs[made++] = h;
            }
            if (made == 0) MeasureWorker(&job);   /* 线程起不来就退化成串行 */
            for (t = 0; t < made; t++) {
                WaitForSingleObject(hs[t], INFINITE);
                CloseHandle(hs[t]);
            }
        } else {
            PostProgress(ctx->hwnd, 2, (s + 1) * 25, root.label + L" 已读取 " +
                         std::to_wstring(list.size()) + L" 个子目录");
        }

        std::sort(list.begin(), list.end(), [](const DirEntry &a, const DirEntry &b) {
            if (a.size != b.size) return a.size > b.size;
            return a.name < b.name;
        });
        root.entries = list;
        pack->roots.push_back(root);
    }

    pack->scannedAt = CurrentTimeTag();
    PostMessageW(ctx->hwnd, WM_APP_TGTDONE, 0, (LPARAM)pack);
    delete ctx;
    return 0;
}

struct TrashCtx {
    HWND hwnd;
    std::wstring scope;
    std::vector<std::wstring> names;
};

/* 移入回收站：优先走 IFileOperation（支持长路径，也不再依赖已废弃的 SHFileOperation） */
static bool RecycleItem(const std::wstring &full, std::wstring &err)
{
    IFileOperation *op = NULL;
    IShellItem *item = NULL;
    HRESULT hr = E_FAIL;
    BOOL aborted = FALSE;

    hr = CoCreateInstance(CLSID_FileOperation, NULL, CLSCTX_ALL, IID_PPV_ARGS(&op));
    if (SUCCEEDED(hr) && op) {
        /* FOF_WANTNUKEWARNING：回收站放不下/被关闭/可移动盘时系统会改为永久删除，此时强制弹系统确认，
           避免静默销毁。它的优先级高于 FOF_NOCONFIRMATION，只有真要永久删除时才会出现。 */
        hr = op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI |
                                   FOF_WANTNUKEWARNING);
        if (SUCCEEDED(hr)) {
            std::wstring sp = FsPath(full);     /* >=248 字符补 \\?\ 前缀 */
            hr = SHCreateItemFromParsingName(sp.c_str(), NULL, IID_PPV_ARGS(&item));
            if (FAILED(hr) && sp != full)
                hr = SHCreateItemFromParsingName(full.c_str(), NULL, IID_PPV_ARGS(&item));
        }
        if (SUCCEEDED(hr) && item) hr = op->DeleteItem(item, NULL);
        if (SUCCEEDED(hr)) hr = op->PerformOperations();
        if (SUCCEEDED(hr)) {
            op->GetAnyOperationsAborted(&aborted);
            if (!aborted) {
                item->Release();
                op->Release();
                return true;
            }
        }
        if (item) item->Release();
        op->Release();
    }

    /* 退回老接口：个别系统上 IFileOperation 不可用时至少还能挪走 */
    {
        SHFILEOPSTRUCTW sop;
        std::wstring doubleNull = full;
        doubleNull.push_back(0);
        doubleNull.push_back(0);
        ZeroMemory(&sop, sizeof(sop));
        sop.wFunc = FO_DELETE;
        sop.pFrom = doubleNull.c_str();
        sop.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;
        if (SHFileOperationW(&sop) == 0 && !sop.fAnyOperationsAborted) return true;
    }
    {
        wchar_t buf[96];
        swprintf(buf, 96, L"移入回收站失败（0x%08X）", (unsigned)hr);
        err = buf;
    }
    return false;
}

/* 工作线程侧再次校验：保护名单、用户排除名单、映射表风险等级（与界面 blocked 规则一致）。
   防止界面选择残留、或扫描后 exclude.txt / 映射表变化时，把不该动的目录挪进回收站。 */
static bool TrashRejected(const DirMap &map, const std::map<std::wstring, std::wstring> &protNames,
                          const std::wstring &scope, const std::wstring &name, const std::wstring &full,
                          std::wstring &why)
{
    std::wstring lower = LowerCase(name);
    std::map<std::wstring, std::wstring>::const_iterator pit = protNames.find(lower);
    if (pit != protNames.end()) {
        why = pit->second.empty() ? L"受保护目录，禁止清理" : pit->second;
        return true;
    }
    if (lower.compare(0, 7, L"onedrive") == 0) { why = L"OneDrive 目录，禁止清理"; return true; }
    if (ExcludeHit(full)) { why = L"在排除名单中，不会被清理"; return true; }

    {
        int slot = ScopeSlot(scope);
        if (slot >= 0) {
            const std::map<std::wstring, MapEntry> &m = map.entries[slot];
            std::map<std::wstring, MapEntry>::const_iterator it = m.find(name);
            if (it != m.end()) {
                const MapEntry &me = it->second;
                if (me.advice == ADV_AVOID || me.risk == L"sensitive" ||
                    (me.category == L"聚合目录" && me.advice != ADV_SAFE)) {
                    why = L"该目录风险等级不允许整目录清理";
                    return true;
                }
            }
        }
    }
    return false;
}

static unsigned __stdcall TrashThread(void *param)
{
    TrashCtx *ctx = (TrashCtx *)param;
    TrashResult *res = new TrashResult();
    DirMap map;
    std::map<std::wstring, std::wstring> protNames;
    std::wstring base = ScopeDir(ctx->scope);
    int i;
    bool comReady = SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));

    LoadDirMap(map);
    protNames = BuildProtectedNameMap(map);
    res->scope = ctx->scope;
    res->label = ScopeLabel(ctx->scope);
    res->baseDir = base;
    res->moved = 0;
    res->failed = 0;
    res->totalSize = 0;

    for (i = 0; i < (int)ctx->names.size(); i++) {
        std::wstring name = ctx->names[i];
        std::wstring full;
        bool bad = false;

        if (g_cancelRequest) break;

        PostProgress(ctx->hwnd, 3, (int)((float)(i + 1) / (float)ctx->names.size() * 100.0f),
                     L"正在移入回收站 · " + name + L"（" + std::to_wstring(i + 1) + L"/" +
                     std::to_wstring(ctx->names.size()) + L"）");

        if (name.empty() || name == L"." || name == L".." ||
            name.find(L'\\') != std::wstring::npos || name.find(L'/') != std::wstring::npos ||
            name.find(L':') != std::wstring::npos) {
            res->failed++;
            res->failures.push_back(std::make_pair(name, L"目录名不合法"));
            continue;
        }
        full = JoinPath(base, name);
        {
            std::wstring why;
            if (TrashRejected(map, protNames, ctx->scope, name, full, why)) {
                res->failed++;
                res->failures.push_back(std::make_pair(name, why.empty() ? L"受保护目录，禁止清理" : why));
                continue;
            }
        }
        if (!PathIsDir(full)) {
            res->failed++;
            res->failures.push_back(std::make_pair(name, L"目录不存在"));
            continue;
        }

        {
            i64 sz;
            std::wstring err;
            if (g_cancelRequest) break;
            sz = MeasureDir(full).size;
            if (RecycleItem(full, err)) {
                DirEntry t;
                t.name = name;
                t.displayName = name;
                t.size = sz;
                t.files = 0;
                res->moved++;
                res->totalSize += sz;
                res->trashed.push_back(t);
            } else {
                res->failed++;
                res->failures.push_back(std::make_pair(name, err.empty() ? L"移入回收站失败" : err));
            }
        }
        (void)bad;
    }

    PostMessageW(ctx->hwnd, WM_APP_TRASHDONE, 0, (LPARAM)res);
    if (comReady) CoUninitialize();
    delete ctx;
    return 0;
}

/* ------------------------------------------------------------------ 入口 */
void BackendInit(void)
{
    g_admin = DetectAdmin();
    ProtectedDirs();        /* 在起工作线程前先建好静态表，避免多线程首次初始化竞争 */
    DirMap warm;
    LoadDirMap(warm);       /* 映射表同样预热一次 */
}

bool DetectAdmin(void)
{
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID adminSid = NULL;
    BOOL isMember = FALSE;
    bool result = false;

    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminSid)) {
        if (CheckTokenMembership(NULL, adminSid, &isMember)) result = isMember ? true : false;
        FreeSid(adminSid);
    }
    return result;
}

void ElevateToAdmin(HWND hwnd)
{
    wchar_t exe[MAX_PATH * 2] = {0};
    SHELLEXECUTEINFOW sei;
    GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    /* 新进程带 --elevated 标记：main 里的单实例检查对它放行，避免新旧进程抢互斥体导致提权后没有任何窗口 */
    sei.lpParameters = L"--elevated";
    sei.lpFile = exe;
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sei)) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    } else {
        SetStatus(L"无法提权，请右键以管理员身份运行", 2);
    }
}

void OpenPath(const std::wstring &path)
{
    if (path.empty() || path == L"所有本地磁盘") { OpenRecycleBin(); return; }
    if (!PathExists(path)) { SetStatus(L"目录不存在", 2); return; }
    ShellExecuteW(NULL, L"open", path.c_str(), NULL, NULL, SW_SHOWNORMAL);
}

void OpenRecycleBin(void)
{
    ShellExecuteW(NULL, L"open", L"shell:RecycleBinFolder", NULL, NULL, SW_SHOWNORMAL);
}

/* 一次只允许一个后台任务：已有任务时拒绝启动（返回 NULL），调用方负责把忙碌标志复位。
   句柄由完成消息的处理端 WorkerJoin() 统一等待并关闭，新任务不会再顶掉旧句柄；
   g_cancelRequest 也不会在旧任务还在跑时被重置。 */
static HANDLE SpawnWorker(unsigned (__stdcall *fn)(void *), void *ctx)
{
    HANDLE h;
    if (g_workerThread) return NULL;
    InterlockedExchange(&g_cancelRequest, 0);
    h = (HANDLE)_beginthreadex(NULL, 0, fn, ctx, 0, NULL);
    if (!h) return NULL;
    InterlockedExchangePointer((PVOID *)&g_workerThread, h);
    return h;
}

void InvalidateMeasureCache(void)
{
    DropMeasureCache(L"");
}

bool StartScan(HWND hwnd)
{
    return StartScanSubset(hwnd, std::vector<int>());
}

bool StartScanSubset(HWND hwnd, const std::vector<int> &ids)
{
    ScanCtx *ctx = new ScanCtx();
    ctx->hwnd = hwnd;
    ctx->ids = ids;
    if (!SpawnWorker(ScanThread, ctx)) { delete ctx; return false; }
    return true;
}

bool StartClean(HWND hwnd, const std::vector<int> &ids)
{
    CleanCtx *ctx = new CleanCtx();
    ctx->hwnd = hwnd;
    ctx->ids = ids;
    if (!SpawnWorker(CleanThread, ctx)) { delete ctx; return false; }
    return true;
}

bool StartTargetScan(HWND hwnd)
{
    TargetCtx *ctx = new TargetCtx();
    ctx->hwnd = hwnd;
    if (!SpawnWorker(TargetThread, ctx)) { delete ctx; return false; }
    return true;
}

bool StartTrash(HWND hwnd, const std::wstring &scope, const std::vector<std::wstring> &names)
{
    TrashCtx *ctx = new TrashCtx();
    ctx->hwnd = hwnd;
    ctx->scope = scope;
    ctx->names = names;
    if (!SpawnWorker(TrashThread, ctx)) { delete ctx; return false; }
    return true;
}