/* ============================================================================
 *  backend.cpp —— 扫描 / 清理 / 回收站 / 指定清除 / 目录映射表解析
 *  全部耗时操作放在工作线程里，通过 PostMessage 回传进度与结果
 * ==========================================================================*/
#include "app.h"
#include <shlobj.h>

#ifndef CSIDL_DOWNLOADS
#define CSIDL_DOWNLOADS 0x0018
#endif
#include <shellapi.h>
#include <process.h>
#include <map>
#include <set>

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
    attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES;
}

static bool PathIsDir(const std::wstring &p)
{
    DWORD attr;
    if (p.empty()) return false;
    attr = GetFileAttributesW(p.c_str());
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

/* 个人目录白名单：这些目录及其内部一律不清理 */
static std::vector<std::wstring> ProtectedDirs(void)
{
    struct { int csidl; } items[] = {
        { CSIDL_PERSONAL }, { CSIDL_DESKTOPDIRECTORY }, { CSIDL_DOWNLOADS }
    };
    std::vector<std::wstring> out;
    for (size_t i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
        wchar_t buf[MAX_PATH * 2] = {0};
        if (SHGetFolderPathW(NULL, items[i].csidl | CSIDL_FLAG_CREATE, NULL, 0, buf) == S_OK)
            out.push_back(LowerCase(buf));
    }
    /* 图片 / 视频 / 音乐：CSIDL 里没有独立项，按约定目录补上 */
    wchar_t myPics[MAX_PATH * 2] = {0};
    if (SHGetFolderPathW(NULL, CSIDL_MYPICTURES, NULL, 0, myPics) == S_OK) {
        std::wstring pic = LowerCase(myPics);
        out.push_back(pic);
        std::wstring parent = pic.substr(0, pic.find_last_of(L'\\'));
        out.push_back(JoinPath(parent, L"videos"));
        out.push_back(JoinPath(parent, L"music"));
        out.push_back(JoinPath(parent, L"视频"));
        out.push_back(JoinPath(parent, L"音乐"));
    }
    return out;
}

static bool IsProtectedPath(const std::wstring &dir)
{
    std::vector<std::wstring> list = ProtectedDirs();
    std::wstring target = LowerCase(dir);
    for (size_t i = 0; i < list.size(); i++) {
        if (target == list[i]) return true;
        if (target.size() > list[i].size() && target.compare(0, list[i].size(), list[i]) == 0 &&
            (target[list[i].size()] == L'\\'))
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

static MeasureInfo MeasureDir(const std::wstring &root)
{
    MeasureInfo m;
    std::vector<std::wstring> stack;
    int entries = 0;
    stack.push_back(root);

    while (!stack.empty()) {
        std::wstring dir = stack.back();
        stack.pop_back();

        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            m.errors++;
            continue;
        }
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            entries++;
            if (entries > MAX_ENTRIES) { m.truncated = true; break; }

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* 跳过链接/联接 */
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(JoinPath(dir, name));
            } else {
                m.size += (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
                m.files++;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (m.truncated) break;
    }
    return m;
}

static void MeasureFilesIn(const std::wstring &dir, const std::wstring &prefixA,
                           const std::wstring &prefixB, const std::wstring &suffix, MeasureInfo &m)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) { m.errors++; return; }
    do {
        std::wstring name = fd.cFileName;
        std::wstring lower;
        if (name == L"." || name == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        lower = LowerCase(name);
        bool hit = false;
        if (!prefixA.empty() && lower.compare(0, prefixA.size(), prefixA) == 0) hit = true;
        if (!prefixB.empty() && lower.compare(0, prefixB.size(), prefixB) == 0) hit = true;
        if (!hit) continue;
        if (!suffix.empty() && (lower.size() < suffix.size() ||
                                lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) != 0))
            continue;

        m.size += (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
        m.files++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* --------------------------------------------------------------- 回收站 */
/* 走 shell32 原生接口：不用起 PowerShell（原来每条都要几百毫秒到几秒） */
static bool MeasureRecycle(i64 &sizeOut)
{
    SHQUERYRBINFO info;
    ZeroMemory(&info, sizeof(info));
    info.cbSize = sizeof(info);
    sizeOut = 0;
    if (FAILED(SHQueryRecycleBinW(NULL, &info))) return false;
    sizeOut = (i64)info.i64Size;
    return true;
}

static bool EmptyRecycle(std::wstring &err)
{
    HRESULT hr = SHEmptyRecycleBinW(NULL, NULL,
                                    SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    if (SUCCEEDED(hr)) return true;                 /* 本来就空时返回 S_FALSE，也算成功 */
    {
        wchar_t buf[96];
        swprintf(buf, 96, L"清空回收站失败（0x%08X）", (unsigned)hr);
        err = buf;
    }
    return false;
}

/* ------------------------------------------------------------------ 目录 */
static void DeleteTree(const std::wstring &dir, CleanReport &rep,
                       std::vector<std::pair<std::wstring, std::wstring> > &failures)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        rep.failed++;
        if (failures.size() < 60) failures.push_back(std::make_pair(dir, L"没有访问权限"));
        return;
    }
    do {
        std::wstring name = fd.cFileName;
        std::wstring full;
        if (name == L"." || name == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        full = JoinPath(dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            DeleteTree(full, rep, failures);
            SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!RemoveDirectoryW(full.c_str()) && failures.size() < 60) {
                /* 目录本身没删掉：通常里面还有被占用的文件 */
                failures.push_back(std::make_pair(full, L"目录内有文件被占用，未能删除"));
            }
        } else {
            i64 sz = (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
            SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(full.c_str())) {
                rep.freed += sz;
                rep.files++;
            } else {
                rep.failed++;
                if (failures.size() < 60)
                    failures.push_back(std::make_pair(full, L"文件被占用或无权限"));
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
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
    c.size = 0; c.files = 0;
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
    c.desc = L"已删除但仍占用磁盘空间的文件，清空后无法恢复。";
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

    for (i = 0; i < (int)roots.size(); i++) {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        if (!PathIsDir(roots[i].dir)) continue;
        h = FindFirstFileW(JoinPath(roots[i].dir, L"*").c_str(), &fd);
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
            h = FindFirstFileW(JoinPath(ff, L"*").c_str(), &fd);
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
        t.exists = true;
        if (MeasureRecycle(sz)) t.size = sz;
        else { t.errors = 1; t.note = L"无法统计回收站占用"; }
        return;
    }
    if (t.path.empty() || IsProtectedPath(t.path) || !PathIsDir(t.path)) return;

    t.exists = true;
    if (t.kind == TK_FILES) {
        MeasureInfo m;
        MeasureFilesIn(t.path, L"thumbcache_", L"iconcache_", L".db", m);
        t.size = m.size; t.files = m.files; t.errors = m.errors;
    } else {
        MeasureInfo m = MeasureDir(t.path);
        t.size = m.size; t.files = m.files; t.errors = m.errors; t.truncated = m.truncated;
    }
}

static CleanCategory ScanCategory(CleanCategory def)
{
    int i;
    i64 totalSize = 0, totalFiles = 0;
    bool anyAdmin = false;

    if (def.id == L"browser-cache") {
        def.targets.clear();
        AppendBrowserTargets(def);
    }

    for (i = 0; i < (int)def.targets.size(); i++) {
        MeasureTarget(def.targets[i]);
        if (def.targets[i].exists) {
            totalSize += def.targets[i].size;
            totalFiles += def.targets[i].files;
            if (def.targets[i].admin) anyAdmin = true;
        }
    }

    def.size = totalSize;
    def.files = totalFiles;
    def.requiresAdmin = anyAdmin;
    def.available = false;
    for (i = 0; i < (int)def.targets.size(); i++)
        if (def.targets[i].exists) { def.available = true; break; }
    return def;
}

/* --------------------------------------------------------------- 干净清理 */
static void CleanOneTarget(CleanTarget &t, CleanReport &rep)
{
    if (t.admin && !g_admin) { rep.note = L"需要管理员权限，已跳过"; return; }

    if (t.kind == TK_RECYCLE) {
        i64 before = 0, after = 0;
        std::wstring err;
        MeasureRecycle(before);
        if (!EmptyRecycle(err)) {
            rep.failed++;
            if (rep.failures.size() < 60) rep.failures.push_back(std::make_pair(L"回收站", err));
            rep.note = L"回收站未能完全清空";
            return;
        }
        MeasureRecycle(after);
        if (before > after) { rep.freed += before - after; }
        return;
    }

    if (!PathIsDir(t.path) || IsProtectedPath(t.path)) { rep.note = L"目录不存在"; return; }

    if (t.kind == TK_FILES) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(JoinPath(t.path, L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            rep.failed++;
            if (rep.failures.size() < 60) rep.failures.push_back(std::make_pair(t.path, L"没有访问权限"));
            return;
        }
        do {
            std::wstring name = fd.cFileName, lower;
            std::wstring full;
            if (name == L"." || name == L"..") continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

            lower = LowerCase(name);
            bool hit = (lower.compare(0, 11, L"thumbcache_") == 0 || lower.compare(0, 10, L"iconcache_") == 0);
            if (!hit) continue;
            if (lower.size() < 3 || lower.compare(lower.size() - 3, 3, L".db") != 0) continue;

            full = JoinPath(t.path, name);
            {
                i64 sz = (i64)fd.nFileSizeLow + ((i64)fd.nFileSizeHigh << 32);
                if (DeleteFileW(full.c_str())) { rep.freed += sz; rep.files++; }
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
    if (rep.failed > 0 && rep.note.empty()) rep.note = L"部分文件被占用或无权限，已跳过";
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
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    std::string bytes;
    if (h == INVALID_HANDLE_VALUE) return false;
    {
        char buf[8192];
        DWORD got = 0;
        while (ReadFile(h, buf, sizeof(buf), &got, NULL) && got > 0)
            bytes.append(buf, got);
    }
    CloseHandle(h);
    if (bytes.size() >= 3 && (BYTE)bytes[0] == 0xEF && (BYTE)bytes[1] == 0xBB && (BYTE)bytes[2] == 0xBF)
        bytes.erase(0, 3);
    {
        int need = MultiByteToWideChar(CP_UTF8, 0, bytes.c_str(), (int)bytes.size(), NULL, 0);
        out.resize(need);
        if (need > 0)
            MultiByteToWideChar(CP_UTF8, 0, bytes.c_str(), (int)bytes.size(), out.data(), need);
    }
    return true;
}

static std::wstring DirMapPath(void)
{
    /* 优先用原生版自带的 data 目录，其次退回原 Electron 工程的数据 */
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

static void LoadDirMap(DirMap &map)
{
    JVal root;
    std::wstring text;
    map.file = DirMapPath();
    if (!ReadFileUtf8(map.file, text)) return;
    {
        size_t i = 0;
        if (!JsonValue(text, i, root, 0) || root.type != JVal::OBJ) return;
    }
    {
        const JVal *entries = root.Get(L"entries");
        if (entries && entries->type == JVal::OBJ) {
            for (size_t s = 0; s < entries->obj.size(); s++) {
                int slot = ScopeSlot(entries->obj[s].first);
                const JVal &scopeObj = entries->obj[s].second;
                if (slot < 0 || scopeObj.type != JVal::OBJ) continue;
                for (size_t e = 0; e < scopeObj.obj.size(); e++) {
                    const std::wstring &name = scopeObj.obj[e].first;
                    const JVal &meta = scopeObj.obj[e].second;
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
                    map.entries[slot][name] = me;
                }
            }
        }
        /* 旧结构：entries 直接是 home */
        if (!entries) {
            const JVal *flat = root.Get(L"entries");
            if (flat && flat->type == JVal::OBJ) {
                for (size_t e = 0; e < flat->obj.size(); e++) {
                    const std::wstring &name = flat->obj[e].first;
                    const JVal &meta = flat->obj[e].second;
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
                    map.entries[0][name] = me;
                }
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

struct ScanCtx { HWND hwnd; };

static unsigned __stdcall ScanThread(void *param)
{
    ScanCtx *ctx = (ScanCtx *)param;
    ScanPack *pack = new ScanPack();
    std::vector<CleanCategory> defs = BuildCatalog();
    int i;

    for (i = 0; i < (int)defs.size(); i++) {
        PostProgress(ctx->hwnd, 0, (int)((float)i / (float)defs.size() * 100.0f),
                     L"正在扫描：" + defs[i].name + L"（" +
                     std::to_wstring(i + 1) + L"/" + std::to_wstring(defs.size()) + L"）");
        try {
            pack->cats.push_back(ScanCategory(defs[i]));
        } catch (...) {
            CleanCategory c = defs[i];
            c.available = false;
            pack->cats.push_back(c);
        }
    }
    PostProgress(ctx->hwnd, 0, 100, L"扫描完成");
    PostMessageW(ctx->hwnd, WM_APP_SCANDONE, 0, (LPARAM)pack);
    delete ctx;
    return 0;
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

    for (k = 0; k < (int)ctx->ids.size(); k++) {
        int idx = ctx->ids[k];
        if (idx < 0 || idx >= (int)defs.size()) continue;
        CleanCategory def = defs[idx];

        PostProgress(ctx->hwnd, 1, (int)((float)k / (float)ctx->ids.size() * 100.0f),
                     L"正在清理：" + def.name + L"（" + std::to_wstring(k + 1) + L"/" +
                     std::to_wstring(ctx->ids.size()) + L"）");

        if (def.id == L"browser-cache") {
            def.targets.clear();
            AppendBrowserTargets(def);
        }

        CleanReport rep;
        rep.name = def.name;
        rep.freed = 0;
        rep.files = 0;
        rep.failed = 0;

        for (i = 0; i < (int)def.targets.size(); i++) {
            CleanReport one;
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

        pack->result.freed += rep.freed;
        pack->result.files += rep.files;
        pack->result.failed += rep.failed;
        pack->result.reports.push_back(rep);
    }
    pack->result.cleanedAt = CurrentTimeTag();
    PostProgress(ctx->hwnd, 1, 100, L"清理完成");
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

        h = FindFirstFileW(JoinPath(base, L"*").c_str(), &fd);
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
                e.blocked = (e.risk == RK_PROTECTED || e.risk == RK_SENSITIVE || e.advice == ADV_AVOID);
                if (e.risk == RK_PROTECTED) e.blocked = true;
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

static unsigned __stdcall TrashThread(void *param)
{
    TrashCtx *ctx = (TrashCtx *)param;
    TrashResult *res = new TrashResult();
    DirMap map;
    std::map<std::wstring, std::wstring> protNames;
    std::wstring base = ScopeDir(ctx->scope);
    int i;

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
            std::wstring lower = LowerCase(name);
            if (protNames.find(lower) != protNames.end() || lower.compare(0, 7, L"onedrive") == 0) {
                res->failed++;
                res->failures.push_back(std::make_pair(name, L"受保护目录，禁止清理"));
                continue;
            }
        }
        if (!PathIsDir(full)) {
            res->failed++;
            res->failures.push_back(std::make_pair(name, L"目录不存在"));
            continue;
        }

        {
            i64 sz = MeasureDir(full).size;
            SHFILEOPSTRUCTW op;
            std::wstring doubleNull = full;
            doubleNull.push_back(0);
            doubleNull.push_back(0);

            ZeroMemory(&op, sizeof(op));
            op.wFunc = FO_DELETE;
            op.pFrom = doubleNull.c_str();
            op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
            if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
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
                res->failures.push_back(std::make_pair(name, L"移入回收站失败"));
            }
        }
        (void)bad;
    }

    PostMessageW(ctx->hwnd, WM_APP_TRASHDONE, 0, (LPARAM)res);
    delete ctx;
    return 0;
}

/* ------------------------------------------------------------------ 入口 */
void BackendInit(void)
{
    g_admin = DetectAdmin();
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
    if (!PathExists(path)) { SetStatus(L"目录不存在", 2); return; }
    ShellExecuteW(NULL, L"open", path.c_str(), NULL, NULL, SW_SHOWNORMAL);
}

/* _beginthreadex 返回的句柄不用就得关掉，否则每扫一次漏一个内核句柄 */
void StartScan(HWND hwnd)
{
    ScanCtx *ctx = new ScanCtx();
    ctx->hwnd = hwnd;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, ScanThread, ctx, 0, NULL);
    if (h) CloseHandle(h); else { delete ctx; }
}

void StartClean(HWND hwnd, const std::vector<int> &ids)
{
    CleanCtx *ctx = new CleanCtx();
    ctx->hwnd = hwnd;
    ctx->ids = ids;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, CleanThread, ctx, 0, NULL);
    if (h) CloseHandle(h); else { delete ctx; }
}

void StartTargetScan(HWND hwnd)
{
    TargetCtx *ctx = new TargetCtx();
    ctx->hwnd = hwnd;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, TargetThread, ctx, 0, NULL);
    if (h) CloseHandle(h); else { delete ctx; }
}

void StartTrash(HWND hwnd, const std::wstring &scope, const std::vector<std::wstring> &names)
{
    TrashCtx *ctx = new TrashCtx();
    ctx->hwnd = hwnd;
    ctx->scope = scope;
    ctx->names = names;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, TrashThread, ctx, 0, NULL);
    if (h) CloseHandle(h); else { delete ctx; }
}