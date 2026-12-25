/* ============================================================================
 *  系统优化 · 执行引擎（原生 C++ 版）
 *  - 注册表：RegCreateKeyEx / RegSetValueEx / RegQueryValueEx
 *  - 服务：SCM（QueryServiceConfig / ChangeServiceConfig / ControlService）
 *  - powercfg / netsh / robocopy / winget / Appx：CreateProcess + 管道抓输出
 *  与 Python 版 optimizer.py 一一对应，日志文案保持一致
 * ==========================================================================*/
#include "engine.h"

#include <windows.h>
#include <shellapi.h>
#include <cwchar>
#include <cwctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace eng {

/* ------------------------------------------------------------------ 日志 */
static LogFn g_logFn = nullptr;

void SetLogger(LogFn fn) { g_logFn = fn; }

static void logMsg(int lv, const std::wstring &s)
{
    if (g_logFn) g_logFn(lv, s.c_str());
}

static std::wstring Fmt(const wchar_t *fmt, ...)
{
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 1024, fmt, ap);
    va_end(ap);
    buf[1023] = 0;
    return std::wstring(buf);
}

static std::wstring Trim(const std::wstring &s)
{
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::wstring Lower(std::wstring s)
{
    for (size_t i = 0; i < s.size(); i++) s[i] = (wchar_t)towlower(s[i]);
    return s;
}

/* ------------------------------------------------------------- 管理员判定 */
bool IsAdmin()
{
    HANDLE tok = nullptr;
    BOOL admin = FALSE;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        TOKEN_ELEVATION el{};
        DWORD n = 0;
        if (GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &n))
            admin = el.TokenIsElevated ? TRUE : FALSE;
        CloseHandle(tok);
    }
    return admin != FALSE;
}

/* --------------------------------------------------------------- 命令行 */
struct CmdOut {
    int code;
    bool timedOut;
    std::wstring out;
};

/* 直接 CreateProcess 启动命令行（不经过 cmd.exe）：
   - 超时用 Job Object 连同子进程树一起结束，并标记 timedOut，调用方不能把被杀当成成功
   - stdin 接 NUL，避免需要读输入的命令碰到无效句柄 */
static CmdOut RunExe(const std::wstring &cmdLine, DWORD timeoutMs = 60000)
{
    CmdOut r;
    r.code = -1;
    r.timedOut = false;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return r;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = hNul ? hNul : nullptr;

    std::wstring mutableCmd = cmdLine;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (hNul) CloseHandle(hNul);
    if (!ok) {
        CloseHandle(rd);
        return r;
    }

    /* 先挂进 Job 再恢复线程，保证 cmd / powershell / robocopy / winget 的子进程都在同一个 Job 里，
       超时或句柄关闭时整棵进程树一起结束 */
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl{};
        jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jl, sizeof(jl));
        if (!AssignProcessToJobObject(job, pi.hProcess)) {
            CloseHandle(job);
            job = nullptr;
        }
    }
    ResumeThread(pi.hThread);

    std::string bytes;
    DWORD start = GetTickCount();
    bool timedOut = false;
    for (;;) {
        /* 超时判断放循环顶部：即使子进程一直狂吐输出，也不会因为 continue 读管道而永远跳过超时 */
        if (GetTickCount() - start > timeoutMs) {
            timedOut = true;
            if (job) TerminateJobObject(job, 1);
            else TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            break;
        }
        DWORD avail = 0;
        if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            char buf[4096];
            DWORD want = avail > sizeof(buf) ? (DWORD)sizeof(buf) : avail;
            DWORD got = 0;
            if (ReadFile(rd, buf, want, &got, nullptr) && got)
                bytes.append(buf, got);
            continue;
        }
        DWORD wait = WaitForSingleObject(pi.hProcess, 20);
        if (wait == WAIT_OBJECT_0) {
            DWORD left = 0;
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &left, nullptr) && left > 0) {
                char buf[4096];
                DWORD want = left > sizeof(buf) ? (DWORD)sizeof(buf) : left;
                DWORD got = 0;
                if (!ReadFile(rd, buf, want, &got, nullptr) || !got) break;
                bytes.append(buf, got);
            }
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    r.timedOut = timedOut;
    r.code = timedOut ? -1 : (int)code;

    if (!bytes.empty()) {
        /* 先按 UTF-8 严格解码（winget / 新版控制台工具输出 UTF-8），不合法再退回本地代码页（cmd 内建命令） */
        std::wstring w;
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.c_str(),
                                    (int)bytes.size(), nullptr, 0);
        if (n > 0) {
            w.resize((size_t)n);
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.c_str(), (int)bytes.size(),
                                &w[0], n);
        } else {
            n = MultiByteToWideChar(CP_ACP, 0, bytes.c_str(), (int)bytes.size(), nullptr, 0);
            if (n > 0) {
                w.resize((size_t)n);
                MultiByteToWideChar(CP_ACP, 0, bytes.c_str(), (int)bytes.size(), &w[0], n);
            }
        }
        r.out = Trim(w);
    }

    if (job) CloseHandle(job);
    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return r;
}

/* 经 cmd.exe /c 执行：只用于代码里写死的固定命令，不拼接任何用户输入 */
static CmdOut RunCmd(const std::wstring &cmd, DWORD timeoutMs = 60000)
{
    return RunExe(L"cmd.exe /c " + cmd, timeoutMs);
}

/* ----------------------------------------------------------------- 注册表 */
static bool SplitHive(const std::wstring &path, HKEY *hive, std::wstring *sub)
{
    size_t p = path.find(L'\\');
    if (p == std::wstring::npos) return false;
    std::wstring h = path.substr(0, p);
    if (h == L"HKCU") *hive = HKEY_CURRENT_USER;
    else if (h == L"HKLM") *hive = HKEY_LOCAL_MACHINE;
    else if (h == L"HKCR") *hive = HKEY_CLASSES_ROOT;
    else if (h == L"HKU") *hive = HKEY_USERS;
    else return false;
    *sub = path.substr(p + 1);
    return true;
}

static bool RegSet(const wchar_t *path, const wchar_t *name, DWORD type,
                   const void *data, DWORD cb)
{
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegCreateKeyExW(hive, sub.c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &k, nullptr)
        != ERROR_SUCCESS)
        return false;
    LONG r = RegSetValueExW(k, name, 0, type, (const BYTE *)data, cb);
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static bool RegDword(const wchar_t *path, const wchar_t *name, DWORD v)
{
    return RegSet(path, name, REG_DWORD, &v, sizeof(v));
}

static bool RegSz(const wchar_t *path, const wchar_t *name, const std::wstring &s,
                  DWORD type = REG_SZ)
{
    DWORD cb = (DWORD)((s.size() + 1) * sizeof(wchar_t));
    return RegSet(path, name, type, s.c_str(), cb);
}

static bool RegBin(const wchar_t *path, const wchar_t *name, const BYTE *b, DWORD n)
{
    return RegSet(path, name, REG_BINARY, b, n);
}

static bool RegGetDword(const wchar_t *path, const wchar_t *name, DWORD *out)
{
    DWORD v = 0, sz = sizeof(v), type = 0;
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegOpenKeyExW(hive, sub.c_str(), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    sz = sizeof(v);
    LONG r = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)&v, &sz);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || type != REG_DWORD) return false;
    *out = v;
    return true;
}

static bool RegGetStr(const wchar_t *path, const wchar_t *name, std::wstring *out)
{
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegOpenKeyExW(hive, sub.c_str(), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    DWORD type = 0, sz = 0;
    LONG r = RegQueryValueExW(k, name, nullptr, &type, nullptr, &sz);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || sz < sizeof(wchar_t)) {
        RegCloseKey(k);
        return false;
    }
    std::wstring buf(sz / sizeof(wchar_t) + 1, L'\0');
    r = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)&buf[0], &sz);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS) return false;
    buf.resize(wcslen(buf.c_str()));
    *out = buf;
    return true;
}

static bool RegGetMulti(const wchar_t *path, const wchar_t *name,
                        std::vector<std::wstring> *out)
{
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegOpenKeyExW(hive, sub.c_str(), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    DWORD type = 0, sz = 0;
    LONG r = RegQueryValueExW(k, name, nullptr, &type, nullptr, &sz);
    if (r != ERROR_SUCCESS || type != REG_MULTI_SZ || sz < 2) {
        RegCloseKey(k);
        return false;
    }
    std::vector<wchar_t> buf(sz / sizeof(wchar_t) + 2, 0);
    r = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)buf.data(), &sz);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS) return false;
    out->clear();
    const wchar_t *p = buf.data();
    while (*p) {
        out->push_back(std::wstring(p));
        p += wcslen(p) + 1;
    }
    return true;
}

static bool RegSetMulti(const wchar_t *path, const wchar_t *name,
                        const std::vector<std::wstring> &vals)
{
    std::wstring data;
    for (size_t i = 0; i < vals.size(); i++) {
        data += vals[i];
        data.push_back(L'\0');
    }
    data.push_back(L'\0');
    DWORD cb = (DWORD)(data.size() * sizeof(wchar_t));
    return RegSet(path, name, REG_MULTI_SZ, data.c_str(), cb);
}

/* 删除一个注册表值（值不存在也算成功） */
static bool RegDeleteVal(const wchar_t *path, const wchar_t *name)
{
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegOpenKeyExW(hive, sub.c_str(), 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return false;
    LONG r = RegDeleteValueW(k, name);
    RegCloseKey(k);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

/* 幂等写 DWORD：已是目标值就跳过 */
static bool ApplyDword(const wchar_t *path, const wchar_t *name, DWORD want,
                       bool warnOnly = false)
{
    DWORD cur = 0;
    if (RegGetDword(path, name, &cur) && cur == want) {
        logMsg(LV_OK, Fmt(L"  %s = %u（已是）", name, (unsigned)want));
        return true;
    }
    if (RegDword(path, name, want)) {
        logMsg(LV_OK, Fmt(L"  %s = %u", name, (unsigned)want));
        return true;
    }
    logMsg(warnOnly ? LV_WARN : LV_FAIL,
           Fmt(L"  %s: 写入失败（需要管理员或系统保护）", name));
    return warnOnly;
}

/* ------------------------------------------------------------------- 服务 */
static bool SvcQueryStart(const wchar_t *name, DWORD *out)
{
    *out = 0xFFFFFFFFu;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_QUERY_CONFIG);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    DWORD need = 0;
    QueryServiceConfigW(svc, nullptr, 0, &need);
    std::vector<BYTE> buf(need ? need : sizeof(QUERY_SERVICE_CONFIGW) + 256);
    bool ok = false;
    if (QueryServiceConfigW(svc, (QUERY_SERVICE_CONFIGW *)buf.data(),
                            (DWORD)buf.size(), &need)) {
        *out = ((QUERY_SERVICE_CONFIGW *)buf.data())->dwStartType;
        ok = true;
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
}

static void SvcStop(const wchar_t *name)
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (svc) {
        SERVICE_STATUS st{};
        if (ControlService(svc, SERVICE_CONTROL_STOP, &st)) {
            /* 等它真正进入 STOPPED 再改配置，否则 ChangeServiceConfig 可能失败 */
            for (int i = 0; i < 100; i++) {
                SERVICE_STATUS_PROCESS ssp{};
                DWORD need = 0;
                if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp,
                                          sizeof(ssp), &need))
                    break;
                if (ssp.dwCurrentState == SERVICE_STOPPED) break;
                Sleep(50);
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

static bool SvcDisable(const wchar_t *name)
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_CHANGE_CONFIG);
    bool ok = false;
    if (svc) {
        ok = ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_DISABLED,
                                  SERVICE_NO_CHANGE, nullptr, nullptr, nullptr,
                                  nullptr, nullptr, nullptr, nullptr) != 0;
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return ok;
}


/* ------------------------------------------------------------------ GUID */
/* 从命令输出里抓第一个 8-4-4-4-12 形式的 GUID（小写） */
static std::wstring ParseGuid(const std::wstring &s)
{
    for (size_t i = 0; i + 36 <= s.size(); i++) {
        bool ok = true;
        for (size_t j = 0; j < 36 && ok; j++) {
            wchar_t c = s[i + j];
            if (j == 8 || j == 13 || j == 18 || j == 23) ok = (c == L'-');
            else ok = iswxdigit(c) != 0;
        }
        if (ok) return Lower(s.substr(i, 36));
    }
    return L"";
}

/* ------------------------------------------------------------- 单项实现 */
static bool IsWin11Build()
{
    std::wstring build;
    if (RegGetStr(L"HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                  L"CurrentBuildNumber", &build)) {
        long b = wcstol(build.c_str(), nullptr, 10);
        if (b >= 22000) return true;
    }
    return false;
}

static bool StepTaskbarCombined()
{
    /* TaskbarGlomLevel 只在 Win10 生效；Win11 任务栏固定合并按钮，写它没有任何效果 */
    if (IsWin11Build()) {
        logMsg(LV_OK, L"  Windows 11 任务栏已固定合并按钮，无需修改（跳过）");
        return true;
    }
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    DWORD cur = 0;
    if (RegGetDword(adv, L"TaskbarGlomLevel", &cur) && cur == 0) {
        logMsg(LV_OK, L"  TaskbarGlomLevel = 0（始终合并，已是）");
        return true;
    }
    if (RegDword(adv, L"TaskbarGlomLevel", 0)) {
        logMsg(LV_OK, L"  TaskbarGlomLevel = 0（始终合并任务栏按钮）");
        return true;
    }
    logMsg(LV_FAIL, L"  写入失败：TaskbarGlomLevel");
    return false;
}

static bool StepPowerPlan()
{
    const wchar_t *kHighPerf = L"8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";
    CmdOut act = RunCmd(L"powercfg /getactivescheme");
    std::wstring lower = Lower(act.out);
    if (act.code == 0 && lower.find(kHighPerf) != std::wstring::npos) {
        logMsg(LV_OK, L"  电源计划已是高性能，跳过");
        return true;
    }
    /* duplicatescheme 会生成一个新 GUID 的方案，激活必须用它输出的新 GUID，
       直接用原始模板 GUID 在部分笔记本（Modern Standby，只有平衡模式）上会失败 */
    CmdOut dup = RunCmd(std::wstring(L"powercfg /duplicatescheme ") + kHighPerf);
    std::wstring g = ParseGuid(dup.out);
    bool created = !g.empty();
    if (g.empty()) g = kHighPerf;
    CmdOut s = RunCmd(std::wstring(L"powercfg /setactive ") + g);
    if (s.code == 0) {
        logMsg(LV_OK, L"  电源计划 → 高性能");
        return true;
    }
    /* 激活失败：把刚复制出来的重复方案删掉，不在电源计划列表里留垃圾 */
    if (created && g != kHighPerf) RunCmd(std::wstring(L"powercfg /delete ") + g);
    logMsg(LV_WARN, L"  切换高性能失败（该系统可能只支持平衡模式，已保持当前计划）");
    return false;
}

static bool StepHibernate()
{
    DWORD hib = 1;
    bool hasHib = RegGetDword(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Power",
                              L"HibernateEnabled", &hib);
    if (hasHib && hib == 0) {
        logMsg(LV_OK, L"  休眠已关闭，跳过");
        return true;
    }
    CmdOut o = RunCmd(L"powercfg /hibernate off");
    if (o.code == 0) {
        logMsg(LV_OK, L"  休眠已关闭");
        return true;
    }
    logMsg(LV_WARN, L"  关闭休眠失败（可能不支持休眠）");
    return false;
}

/* 把服务启动类型改回指定值，并尽量把它启动起来（关闭优化时用） */
static bool SvcSetStart(const wchar_t *name, DWORD startType)
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    bool ok = false;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_CHANGE_CONFIG | SERVICE_START);
    if (svc) {
        ok = ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, startType, SERVICE_NO_CHANGE,
                                  nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                  nullptr) != 0;
        if (ok && startType != SERVICE_DISABLED) StartServiceW(svc, 0, nullptr);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return ok;
}

static bool StepDisableService(const wchar_t *name)
{
    DWORD st = 0;
    if (!SvcQueryStart(name, &st)) {
        logMsg(LV_INFO, Fmt(L"  服务 %s 不存在，跳过", name));
        return true;
    }
    if (st == SERVICE_DISABLED) {
        logMsg(LV_OK, Fmt(L"  服务 %s 已是 disabled，跳过", name));
        return true;
    }
    SvcStop(name);
    if (SvcDisable(name)) {
        logMsg(LV_OK, Fmt(L"  服务 %s → disabled", name));
        return true;
    }
    logMsg(LV_WARN, Fmt(L"  %s: 需要管理员权限才能禁用服务", name));
    return false;
}

static bool StepOneDriveAutostart()
{
    /* 删除 Run 值（不要写成空字符串），不强行结束正在同步的 OneDrive 进程 */
    std::wstring od;
    if (RegGetStr(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                  L"OneDrive", &od) && !od.empty()) {
        if (RegDeleteVal(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"OneDrive")) {
            logMsg(LV_OK, L"  OneDrive 自启已移除（当前正在运行的 OneDrive 不受影响，下次登录不再自启）");
            return true;
        }
        logMsg(LV_WARN, L"  OneDrive 自启: 删除失败");
        return false;
    }
    logMsg(LV_OK, L"  OneDrive 自启已禁用，跳过");
    return true;
}

static bool StepAnimations()
{
    /* MinAnimate=0 才是关闭（1 是开启） */
    std::wstring anim;
    if (RegGetStr(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", &anim) &&
        anim == L"0") {
        logMsg(LV_OK, L"  窗口动画已关闭（已是）");
        return true;
    }
    if (RegSz(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", L"0")) {
        logMsg(LV_OK, L"  窗口动画 → 关闭");
        return true;
    }
    logMsg(LV_WARN, L"  窗口动画: 写入失败");
    return false;
}

static bool StepMenuDelay()
{
    std::wstring delay;
    if (RegGetStr(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay", &delay) &&
        (delay == L"0" || delay == L"20")) {
        logMsg(LV_OK, L"  菜单弹出延迟已是最短（已是）");
        return true;
    }
    if (RegSz(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay", L"0")) {
        logMsg(LV_OK, L"  菜单弹出延迟 → 0");
        return true;
    }
    logMsg(LV_WARN, L"  菜单延迟: 写入失败");
    return false;
}

static bool StepNoReboot()
{
    const wchar_t *path =
        L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU";
    DWORD cur = 0;
    if (RegGetDword(path, L"NoAutoRebootWithLoggedOnUsers", &cur) && cur == 1) {
        logMsg(LV_OK, L"  已禁止更新自动重启（已是）");
        return true;
    }
    if (RegDword(path, L"NoAutoRebootWithLoggedOnUsers", 1)) {
        logMsg(LV_OK, L"  已禁止更新自动重启");
        return true;
    }
    logMsg(LV_FAIL, L"  需要管理员权限才能写入 WindowsUpdate 策略");
    return false;
}

static bool StepFirewall()
{
    CmdOut cur = RunCmd(L"netsh advfirewall show allprofiles state");
    /* 按行按词识别状态：英文输出是「State   ON / OFF」，中文输出是「状态  启用 / 关闭」。
       不能对整段输出做 on/off 子串匹配——"Configuration"/"Connection" 之类的单词里也含 on，
       会导致把已关闭误判成没关、或者反过来。 */
    bool anyOn = false, anyOff = false;
    size_t pos = 0;
    const std::wstring &o = cur.out;
    while (pos <= o.size()) {
        size_t nl = o.find(L'\n', pos);
        std::wstring line = o.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        size_t i = 0;
        while (i < line.size()) {
            while (i < line.size() && iswspace(line[i])) i++;
            size_t j = i;
            while (j < line.size() && !iswspace(line[j])) j++;
            if (j > i) {
                std::wstring w = Lower(line.substr(i, j - i));
                while (!w.empty() && (w.back() == L'.' || w.back() == L':' || w.back() == L'\r'))
                    w.pop_back();
                if (w == L"on" || w == L"启用") anyOn = true;
                else if (w == L"off" || w == L"关闭") anyOff = true;
            }
            i = j;
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    if (cur.code == 0 && anyOff && !anyOn) {
        logMsg(LV_OK, L"  防火墙已是关闭状态，跳过");
        return true;
    }
    CmdOut r = RunCmd(L"netsh advfirewall set allprofiles state off");
    if (r.code == 0) {
        logMsg(LV_OK, L"  防火墙 → 关闭（域 / 专用 / 公用）");
        return true;
    }
    logMsg(LV_FAIL, L"  防火墙: 关闭失败（需要管理员权限）");
    return false;
}

static bool StepPagefile(const Params &p)
{
    wchar_t letter = p.drive.empty() ? L'D' : (wchar_t)towupper(p.drive[0]);
    if (!(letter >= L'A' && letter <= L'Z')) {
        logMsg(LV_FAIL, L"  盘符无效，已中止（未改动任何页面文件设置）");
        return false;
    }
    wchar_t root[4] = { letter, L':', L'\\', 0 };
    if (GetDriveTypeW(root) != DRIVE_FIXED) {
        logMsg(LV_FAIL, Fmt(L"  %c: 不存在或不是本地固定磁盘，已中止（未改动任何页面文件设置）",
                            letter));
        return false;
    }

    int initMb = p.initMb, maxMb = p.maxMb;
    if (initMb < 128 || initMb > 262144 || maxMb < initMb || maxMb > 262144) {
        logMsg(LV_FAIL, Fmt(L"  页面文件大小不合理（%d–%d MB）：允许 128–262144MB 且最大≥初始，已中止",
                            initMb, maxMb));
        return false;
    }
    ULARGE_INTEGER avail{};
    if (!GetDiskFreeSpaceExW(root, &avail, nullptr, nullptr)) {
        logMsg(LV_FAIL, Fmt(L"  无法读取 %c: 可用空间，已中止", letter));
        return false;
    }
    ULONGLONG need = (ULONGLONG)initMb * 1024ULL * 1024ULL + 256ULL * 1024ULL * 1024ULL;
    if (avail.QuadPart < need) {
        logMsg(LV_FAIL, Fmt(L"  %c: 可用空间不足（至少需要 %dMB，含 256MB 余量），已中止",
                            letter, initMb));
        return false;
    }

    const wchar_t *mm =
        L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";

    std::vector<std::wstring> list;
    RegGetMulti(mm, L"PagingFiles", &list);

    std::vector<std::wstring> kept;
    for (size_t i = 0; i < list.size(); i++) {
        if (!list[i].empty() && (wchar_t)towupper(list[i][0]) == letter) continue;
        kept.push_back(list[i]);
    }
    kept.push_back(Fmt(L"%c:\\pagefile.sys %d %d", letter, initMb, maxMb));

    /* 先写列表、再关自动管理：任一步失败都不会留下「自动管理已关、列表又没写进去」的状态 */
    if (!RegSetMulti(mm, L"PagingFiles", kept)) {
        logMsg(LV_FAIL, L"  写入 PagingFiles 失败（需管理员），已中止");
        return false;
    }
    DWORD autoCur = 1;
    if (RegGetDword(mm, L"AutomaticManagedPagefile", &autoCur) && autoCur == 0) {
        logMsg(LV_OK, L"  自动管理页面文件已是关闭（已是）");
    } else if (RegDword(mm, L"AutomaticManagedPagefile", 0)) {
        logMsg(LV_OK, L"  自动管理页面文件 → 关闭");
    } else {
        logMsg(LV_FAIL, L"  关闭自动管理页面文件失败（需管理员）；列表已写入但自动管理仍生效");
        return false;
    }
    logMsg(LV_OK, Fmt(L"  页面文件 → %c:\\pagefile.sys (%d-%dMB)", letter, initMb, maxMb));
    logMsg(LV_WARN, L"  提示：页面文件改动需重启生效");
    return true;
}

static bool StepDefender()
{
    const wchar_t *policies = L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender";
    const wchar_t *realtime =
        L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection";
    struct D {
        const wchar_t *path;
        const wchar_t *name;
    };
    const D items[] = {
        { policies, L"DisableAntiSpyware" },
        { policies, L"DisableAntiVirus" },
        { policies, L"DisableRealtimeMonitoring" },
        { policies, L"DisableSpecialRunningModes" },
        { policies, L"DisableRoutinelyTakingAction" },
        { realtime, L"DisableBehaviorMonitoring" },
        { realtime, L"DisableOnAccessProtection" },
        { realtime, L"DisableScanOnRealtimeEnable" },
        { realtime, L"DisableRealtimeMonitoring" },
    };
    bool ok = true, changed = false;
    for (size_t i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
        DWORD cur = 0;
        if (RegGetDword(items[i].path, items[i].name, &cur) && cur == 1) continue;
        changed = true;
        if (!RegDword(items[i].path, items[i].name, 1)) ok = false;
    }
    if (!changed)
        logMsg(LV_OK, L"  Defender 策略已写入（已是）");
    else if (ok)
        logMsg(LV_WARN, L"  Defender 策略已写入；注意 Win10/11 客户端开了「篡改防护」时这些键会被忽略或拦下，"
                        L"是否真正生效请到 Windows 安全中心确认");
    else
        logMsg(LV_WARN, L"  部分项写入失败（需管理员 / 防篡改开启）");
    return ok;
}

/* ------------------------------------------------------------ 预装推广清单 */
const BloatItem BLOAT[] = {
    { L"Microsoft Teams", L"Teams$|Teams\\.", L"MicrosoftTeams" },
    { L"Xbox 应用", L"XboxApp|Xbox\\.App", L"Microsoft.XboxApp" },
    /* 只匹配 Xbox 游戏栏本体；不再匹配 XboxIdentity（Xbox Identity Provider，删了会影响 Game Pass/微软游戏登录） */
    { L"Xbox 游戏吧", L"XboxGamingOverlay", L"Microsoft.XboxGamingOverlay" },
    { L"糖果传奇 Candy Crush", L"CandyCrush|CandySaga", L"king.com.CandyCrushSaga" },
    { L"微软纸牌 Solitaire", L"Solitaire|MicrosoftSolitaire",
      L"Microsoft.MicrosoftSolitaireCollection" },
    { L"画图 3D Paint 3D", L"Paint3D|MSPaint", L"Microsoft.MSPaint" },
    { L"Clipchamp 视频编辑器", L"Clipchamp", L"Microsoft.Clipchamp" },
    { L"Outlook 新版邮件", L"OutlookForWindows", L"Microsoft.OutlookForWindows" },
    { L"旧版邮件与日历", L"Communicationsapps|Calendar$|Mail$", nullptr },
    { L"人脉 People", L"People$|MicrosoftPeople", nullptr },
    { L"3D 查看器 / 3D Builder", L"3DBuilder|3DViewer", nullptr },
    { L"Spotify", L"Spotify", L"Spotify.Spotify" },
    { L"TikTok", L"TikTok", nullptr },
    { L"Instagram", L"Instagram", nullptr },
    { L"Facebook", L"Facebook", nullptr },
    { L"获取帮助 Get Help", L"GetHelp|MicrosoftGetHelp", nullptr },
    { L"入门提示 Get Started", L"GetStarted|MicrosoftStarter", nullptr },
    { L"Office Hub", L"OfficeHub|MicrosoftOfficeHub", nullptr },
    { L"旧版 Groove 音乐/电影", L"ZuneMusic|ZuneVideo", nullptr },
    { L"旧版 Messaging 消息", L"Messaging$", nullptr },
};
static_assert(sizeof(BLOAT) / sizeof(BLOAT[0]) == BLOAT_COUNT, "BLOAT 条目数与 engine.h 不一致");

static bool StepUninstall(const Params &p)
{
    if (p.bloatSelection.empty()) {
        logMsg(LV_INFO, L"  未选择任何预装应用，跳过");
        return true;
    }

    /* 收集 Appx 正则与 winget ID */
    std::wstring patterns;
    std::vector<std::wstring> wingets;
    int n = 0;
    for (size_t k = 0; k < p.bloatSelection.size(); k++) {
        int idx = p.bloatSelection[k];
        if (idx < 0 || idx >= BLOAT_COUNT) continue;
        if (n++) patterns += L", ";
        patterns += Fmt(L"'%s'", BLOAT[idx].appx);
        if (BLOAT[idx].winget) wingets.push_back(BLOAT[idx].winget);
    }
    if (n == 0) {
        logMsg(LV_INFO, L"  未匹配到任何预装应用，跳过");
        return true;
    }

    bool ok = true;

    /* Appx 清理：写临时 ps1 再执行，避免命令行引号地狱。
       - 非管理员时 Get-AppxPackage -AllUsers 必然失败，不再吞掉错误假报「完成」
       - 同时清理预置(provisioned)包，否则新建系统用户后这些应用会被重新装上 */
    if (!IsAdmin()) {
        logMsg(LV_FAIL, L"  Appx 清理需要管理员权限，已跳过（winget 部分仍会尝试）");
        ok = false;
    } else {
        std::wstring script;
        script += L"$ErrorActionPreference = 'Stop'\r\n";
        script += L"$patterns = @(" + patterns + L")\r\n";
        script += L"try { $all = @(Get-AppxPackage -AllUsers -ErrorAction Stop) } "
                  L"catch { Write-Host 'NEED_ADMIN'; exit 3 }\r\n";
        script += L"$names = @($all | Select-Object -ExpandProperty Name -Unique)\r\n";
        script += L"$targets = @($names | Where-Object { $pn = $_; "
                  L"@($patterns | Where-Object { $pn -match $_ }).Count -gt 0 })\r\n";
        script += L"if ($targets.Count -eq 0) { Write-Host 'NO_MATCH' }\r\n";
        script += L"foreach ($t in $targets) {\r\n";
        script += L"  Write-Host ('Appx: ' + $t)\r\n";
        script += L"  try {\r\n";
        script += L"    Get-AppxPackage -Name $t -AllUsers | ForEach-Object {\r\n";
        script += L"      try { Remove-AppxPackage -Package $_.PackageFullName -AllUsers -ErrorAction Stop }\r\n";
        script += L"      catch { try { Remove-AppxPackage -Package $_.PackageFullName -ErrorAction SilentlyContinue } catch {} }\r\n";
        script += L"    }\r\n";
        script += L"  } catch {}\r\n";
        script += L"}\r\n";
        script += L"try {\r\n";
        script += L"  $prov = @(Get-AppxProvisionedPackage -Online -ErrorAction SilentlyContinue | "
                  L"Where-Object { $dn = $_.DisplayName; @($patterns | Where-Object { $dn -match $_ }).Count -gt 0 })\r\n";
        script += L"  foreach ($p in $prov) {\r\n";
        script += L"    Write-Host ('Prov: ' + $p.DisplayName)\r\n";
        script += L"    Remove-AppxProvisionedPackage -Online -PackageName $p.PackageName -ErrorAction SilentlyContinue | Out-Null\r\n";
        script += L"  }\r\n";
        script += L"} catch {}\r\n";
        script += L"try {\r\n";
        script += L"  $still = @(Get-AppxPackage -AllUsers | Select-Object -ExpandProperty Name -Unique | "
                  L"Where-Object { $pn = $_; @($patterns | Where-Object { $pn -match $_ }).Count -gt 0 })\r\n";
        script += L"  Write-Host ('LEFT: ' + $still.Count)\r\n";
        script += L"} catch { Write-Host 'LEFT: 0' }\r\n";
        script += L"Write-Host 'DONE'\r\n";
        script += L"exit 0\r\n";

        wchar_t tmpDir[MAX_PATH];
        GetTempPathW(MAX_PATH, tmpDir);
        wchar_t tmpFile[MAX_PATH];
        /* 用系统生成的不重复文件名，别用固定名：固定名等于给提权留了可预测的落点 */
        if (!GetTempFileNameW(tmpDir, L"qyo", 0, tmpFile)) {
            logMsg(LV_WARN, L"  无法创建临时脚本，跳过 Appx 清理");
            ok = false;
            tmpFile[0] = 0;
        }
        if (tmpFile[0]) {
            HANDLE h = CreateFileW(tmpFile, GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                logMsg(LV_WARN, L"  临时脚本无法写入，跳过 Appx 清理");
                ok = false;
                DeleteFileW(tmpFile);
            } else {
                /* 纯 ASCII 脚本：直接按 UTF-8（与 ASCII 等价）写入，无 BOM */
                std::string utf8;
                int need = WideCharToMultiByte(CP_UTF8, 0, script.c_str(),
                                               (int)script.size(), nullptr, 0, nullptr, nullptr);
                if (need > 0) {
                    utf8.resize((size_t)need);
                    WideCharToMultiByte(CP_UTF8, 0, script.c_str(), (int)script.size(),
                                        &utf8[0], need, nullptr, nullptr);
                }
                DWORD written = 0;
                BOOL wrote = need > 0 &&
                             WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr) &&
                             written == (DWORD)utf8.size();
                CloseHandle(h);
                if (!wrote) {
                    logMsg(LV_WARN, L"  临时脚本写入失败，跳过 Appx 清理");
                    ok = false;
                    DeleteFileW(tmpFile);
                } else {
                    /* 直接调 powershell.exe 全路径，不再套一层 cmd /c，临时目录带空格或特殊字符也不受影响 */
                    wchar_t sysDir[MAX_PATH] = { 0 };
                    GetSystemDirectoryW(sysDir, MAX_PATH);
                    std::wstring ps = std::wstring(sysDir) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
                    CmdOut r = RunExe(L"\"" + ps + L"\" -NoProfile -ExecutionPolicy Bypass -File \""
                                      + std::wstring(tmpFile) + L"\"", 180000);

                    bool needAdmin = false, done = false, noMatch = false;
                    int appxCount = 0, provCount = 0, left = 0;
                    size_t pos = 0;
                    while (pos <= r.out.size()) {
                        size_t nl = r.out.find(L'\n', pos);
                        std::wstring line = Trim(r.out.substr(pos, nl == std::wstring::npos
                                                                      ? std::wstring::npos
                                                                      : nl - pos));
                        if (line == L"NEED_ADMIN") needAdmin = true;
                        else if (line == L"DONE") done = true;
                        else if (line == L"NO_MATCH") noMatch = true;
                        else if (line.compare(0, 6, L"Appx: ") == 0) {
                            appxCount++;
                            logMsg(LV_OK, L"  移除 Appx：" + line.substr(6));
                        } else if (line.compare(0, 6, L"Prov: ") == 0) {
                            provCount++;
                            logMsg(LV_OK, L"  移除预置包：" + line.substr(6));
                        } else if (line.compare(0, 6, L"LEFT: ") == 0) {
                            left = _wtoi(line.c_str() + 6);
                        }
                        if (nl == std::wstring::npos) break;
                        pos = nl + 1;
                    }

                    if (needAdmin || r.code == 3) {
                        logMsg(LV_FAIL, L"  Appx 清理失败：Get-AppxPackage -AllUsers 需要管理员权限");
                        ok = false;
                    } else if (r.timedOut || !done) {
                        logMsg(LV_WARN, Fmt(L"  Appx 清理未正常完成（exit %d）", r.code));
                        ok = false;
                    } else if (noMatch || (appxCount == 0 && provCount == 0)) {
                        logMsg(LV_INFO, L"  没有匹配到已安装的预装包（可能已经卸载过）");
                    } else {
                        logMsg(LV_OK, Fmt(L"  Appx 清理完成：处理包 %d 个，预置包 %d 个", appxCount,
                                          provCount));
                        if (left > 0) {
                            logMsg(LV_WARN, Fmt(L"  仍有 %d 个包未能移除（被系统占用或受保护）", left));
                            ok = false;
                        }
                    }
                    DeleteFileW(tmpFile);
                }
            }
        }
    }

    /* winget 逐个试 */
    for (size_t i = 0; i < wingets.size(); i++) {
        CmdOut r = RunCmd(L"winget uninstall --id " + wingets[i] + L" -e --silent", 90000);
        std::wstring lo = Lower(r.out);
        if (r.code == 0)
            logMsg(LV_OK, L"  winget 卸载 " + wingets[i]);
        else if (lo.find(L"not found") != std::wstring::npos ||
                 lo.find(L"没有找到") != std::wstring::npos)
            logMsg(LV_INFO, L"  winget " + wingets[i] + L": 未安装，跳过");
        else if (lo.find(L"不是内部或外部命令") != std::wstring::npos ||
                 lo.find(L"is not recognized") != std::wstring::npos) {
            logMsg(LV_INFO, L"  系统里没有 winget（或不在 PATH），跳过 winget 卸载");
            break;
        } else {
            logMsg(LV_WARN, Fmt(L"  winget %s: exit %d", wingets[i].c_str(), r.code));
            ok = false;
        }
    }
    return ok;
}

/* 脱离本进程启动一个后台程序：不等它退出、也不放进 Job（否则超时会连它的子进程一起杀掉） */
static void SpawnDetached(const std::wstring &cmdLine)
{
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring m = cmdLine;
    if (CreateProcessW(nullptr, &m[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                       &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static bool ExplorerAlive()
{
    return FindWindowW(L"Progman", nullptr) != nullptr ||
           FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr;
}

static bool StepRestartExplorer()
{
    /* taskkill：0 = 已结束；128 = 没有找到 explorer 进程（原本就没在运行）；其它多为拒绝访问 */
    CmdOut k = RunCmd(L"taskkill /f /im explorer.exe", 20000);
    if (k.timedOut || (k.code != 0 && k.code != 128)) {
        logMsg(LV_FAIL, Fmt(L"  无法结束资源管理器（taskkill 退出码 %d，可能需要管理员权限），未重启",
                            k.code));
        return false;
    }
    bool gone = false;
    for (int i = 0; i < 30 && !gone; i++) {
        Sleep(100);
        gone = !ExplorerAlive();
    }
    if (!gone) {
        logMsg(LV_FAIL, L"  资源管理器进程未能结束，未重启");
        return false;
    }
    Sleep(300);

    bool started = false;
    if (IsAdmin()) {
        /* 从提权进程直接 ShellExecute("explorer.exe") 可能得到一个带管理员令牌的 shell
           （拖放、映射盘会异常）。用 runas /trustlevel 以普通用户权限启动。
           注意 runas 可能会一直等到 explorer 退出，所以只能脱离本进程启动，不能挂进 RunExe 的 Job，
           否则轮询超时会把 explorer 一起杀掉；这里启动后轮询窗口出现，没起来再兜底 */
        wchar_t sys[MAX_PATH] = { 0 };
        GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring cmd = std::wstring(L"\"") + sys + L"\\runas.exe\" /trustlevel:0x20000 explorer.exe";
        SpawnDetached(cmd);
    } else {
        ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
    }
    for (int i = 0; i < 40 && !started; i++) {
        Sleep(150);
        started = ExplorerAlive();
    }
    if (!started && IsAdmin()) {
        /* runas 降权启动没成功，兜底：直接启动 explorer（此时会是管理员令牌，但总比没有桌面好） */
        ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
        for (int i = 0; i < 20 && !started; i++) {
            Sleep(150);
            started = ExplorerAlive();
        }
    }
    if (!started) {
        logMsg(LV_FAIL, L"  资源管理器未能重新启动，请按 Ctrl+Shift+Esc 手动运行 explorer.exe");
        return false;
    }
    logMsg(LV_OK, L"  资源管理器已重启");
    return true;
}

/* 规范化迁移目标目录：去空白、统一斜杠、去掉末尾多余反斜杠 */
static bool NormalizeTargetDir(const std::wstring &in, std::wstring *out, bool *err)
{
    *err = false;
    std::wstring s = in;
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) s.clear();
    else {
        size_t b = s.find_last_not_of(L" \t\r\n");
        s = s.substr(a, b - a + 1);
    }
    if (s.empty()) s = L"D:\\用户文件夹";
    /* 引号会破坏 robocopy 命令行参数；< > | ? * 不是合法路径字符；% 在 REG_EXPAND_SZ 下会被展开 */
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = s[i];
        if (c < 32 || c == L'"' || c == L'<' || c == L'>' || c == L'|' || c == L'?' ||
            c == L'*' || c == L'%') {
            *err = true;
            return false;
        }
    }
    for (size_t i = 0; i < s.size(); i++)
        if (s[i] == L'/') s[i] = L'\\';
    if (s.size() == 2 && iswalpha(s[0]) && s[1] == L':') s += L'\\';   /* "D:" → "D:\\" */
    bool abs = (s.size() >= 3 && iswalpha(s[0]) && s[1] == L':' && s[2] == L'\\') ||
               (s.size() >= 3 && s[0] == L'\\' && s[1] == L'\\');
    if (!abs) {
        *err = true;
        return false;
    }
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    /* 盘符根（"D:\\"）保留末尾反斜杠，拼子目录时单独处理 */
    *out = s;
    return true;
}

static std::wstring JoinDir(const std::wstring &base, const wchar_t *sub)
{
    if (!base.empty() && base.back() == L'\\') return base + sub;
    return base + L"\\" + sub;
}

static bool StepMigrate(const Params &p)
{
    std::wstring root;
    bool err = false;
    if (!NormalizeTargetDir(p.migrateTarget, &root, &err)) {
        logMsg(LV_FAIL, L"  目标路径无效（需要形如 D:\\用户文件夹 的绝对路径，且不能含引号或 < > | ? * % 等字符），已中止");
        return false;
    }
    CreateDirectoryW(root.c_str(), nullptr);

    wchar_t prof[MAX_PATH] = { 0 };
    GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
    std::wstring profile = prof;
    if (profile.empty()) {
        logMsg(LV_FAIL, L"  读不到 USERPROFILE，无法迁移");
        return false;
    }

    wchar_t sys[MAX_PATH] = { 0 };
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring robocopyExe = std::wstring(L"\"") + sys + L"\\robocopy.exe\"";

    struct Pair {
        const wchar_t *sub;
        const wchar_t *regName;
    };
    const Pair pairs[] = {
        { L"Desktop", L"Desktop" },
        { L"Documents", L"Personal" },
        { L"Downloads", L"{374DE290-123F-4565-9164-39C4925E467B}" },
    };

    const wchar_t *usf =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";

    bool ok = true;
    bool anyMoved = false;
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        std::wstring src = profile + L"\\" + pairs[i].sub;
        std::wstring dst = JoinDir(root, pairs[i].sub);

        /* 源和目标是同一个目录时 robocopy 只会报错，直接跳过，别碰注册表 */
        if (Lower(src) == Lower(dst)) {
            logMsg(LV_FAIL, Fmt(L"  %s: 目标与源目录相同（%s），跳过且不改注册表",
                                pairs[i].sub, dst.c_str()));
            ok = false;
            continue;
        }

        CreateDirectoryW(dst.c_str(), nullptr);
        logMsg(LV_INFO, L"  复制 " + std::wstring(pairs[i].sub) + L": " + src + L" → " + dst);
        /* 直接 CreateProcess 调 robocopy，不经 cmd：路径里的 & % ^ 等字符不会被 shell 解释 */
        std::wstring cmd = robocopyExe + L" \"" + src + L"\" \"" + dst +
                           L"\" /E /XO /R:1 /W:1 /NFL /NDL /NJH /NJS /NP";
        CmdOut r = RunExe(cmd, 180000);
        if (r.timedOut) {
            logMsg(LV_FAIL, Fmt(L"  %s 复制超时（超过 180 秒）已被终止，注册表保持不变", pairs[i].sub));
            ok = false;
            continue;
        }
        if (r.code < 0 || r.code > 7) {
            logMsg(LV_FAIL, Fmt(L"  %s robocopy 异常退出码 %d，注册表保持不变", pairs[i].sub, r.code));
            ok = false;
            continue;
        }
        logMsg(LV_OK, L"  " + std::wstring(pairs[i].sub) + L" 复制完成");

        /* 先记下原注册表值（以便手动回滚），复制成功后才写入新位置 */
        std::wstring oldVal;
        if (RegGetStr(usf, pairs[i].regName, &oldVal))
            logMsg(LV_INFO, Fmt(L"  原 %s = %s（已记录，可手动还原）", pairs[i].regName, oldVal.c_str()));
        if (!RegSz(usf, pairs[i].regName, dst, REG_EXPAND_SZ)) {
            logMsg(LV_FAIL, Fmt(L"  注册表 %s 写入失败", pairs[i].regName));
            ok = false;
        } else {
            anyMoved = true;
            logMsg(LV_OK, Fmt(L"  注册表 %s = %s", pairs[i].regName, dst.c_str()));
        }
    }

    if (anyMoved) logMsg(LV_INFO, L"  注册表已更新，重启资源管理器或重新登录后生效");
    else logMsg(LV_WARN, L"  没有目录迁移成功");
    logMsg(LV_WARN, L"  原 C 盘文件保留未删除，请确认后手动清理");
    return ok;
}

static bool StepHideExtensions()
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    DWORD cur = 0;
    if (RegGetDword(adv, L"HideFileExt", &cur) && cur == 1) {
        logMsg(LV_OK, L"  HideFileExt = 1（隐藏扩展名，已是）");
        return true;
    }
    if (RegDword(adv, L"HideFileExt", 1)) {
        logMsg(LV_OK, L"  HideFileExt = 1（隐藏扩展名）");
        return true;
    }
    logMsg(LV_FAIL, L"  写入失败：HideFileExt");
    return false;
}

/* --------------------------------------------------------------- 优化项清单 */
const ItemDef ITEMS[] = {
    /* 文件资源管理器（显示文件扩展名也在本组显示，见 IT_APPS_HIDE_EXT） */
    { L"文件资源管理器", L"Win+E 打开「此电脑」", L"开 = Win+E 进入此电脑；关 = 系统默认",
      false, CFM_NONE, false, true, false },
    { L"文件资源管理器", L"显示隐藏文件", L"开 = 显示隐藏项目；关 = 不显示",
      false, CFM_NONE, false, true, false },
    { L"文件资源管理器", L"快捷方式「- 快捷方式」后缀", L"开 = 显示后缀；关 = 去掉后缀",
      true, CFM_NONE, false, true, false },

    /* 任务栏与开始菜单 */
    { L"任务栏与开始菜单", L"任务栏搜索框", L"开 = 显示搜索框；关 = 隐藏",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"任务栏小组件", L"开 = 显示；关 = 隐藏（Win11 / 旧版键一起处理）",
      true, CFM_NONE, false, true, false },
    { nullptr, L"任务栏小组件（旧版键）", L"已并入「任务栏小组件」",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"任务栏聊天", L"开 = 显示聊天 / Teams 按钮；关 = 隐藏",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"任务栏任务视图按钮", L"开 = 显示；关 = 隐藏",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"任务栏 Copilot 按钮", L"开 = 显示；关 = 隐藏",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"开始菜单常用程序跟踪", L"开 = 跟踪常用程序；关 = 不跟踪",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"开始菜单最近文档", L"开 = 显示；关 = 隐藏",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"任务栏资讯与兴趣", L"开 = 显示；关 = 关闭",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"Windows Copilot（策略）", L"开 = 允许；关 = 策略禁用",
      true, CFM_NONE, false, true, false },
    { L"任务栏与开始菜单", L"任务栏按钮始终合并", L"开 = 始终合并；仅 Win10 生效，Win11 已固定合并",
      false, CFM_NONE, false, true, false },

    /* 隐私与广告 */
    { L"隐私与广告", L"广告 ID", L"开 = 允许个性化广告；关 = 关闭广告 ID",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"活动历史", L"开 = 记录活动历史；关 = 关闭",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"诊断数据详细级别", L"开 = 发送可选 / 完整诊断；关 = 仅发送必需数据",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"输入个性化与手写数据收集", L"开 = 允许收集；关 = 关闭",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"系统推荐与建议内容", L"开 = 显示推荐与建议；关 = 关闭",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"锁屏 Windows 聚焦轮换", L"开 = 轮换壁纸与提示；关 = 关闭",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"后台静默安装推广应用", L"开 = 允许静默安装；关 = 禁止",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"OneDrive 同步通知", L"开 = 显示通知；关 = 关闭",
      true, CFM_NONE, false, true, false },
    { L"隐私与广告", L"搜索 Bing 网络搜索", L"开 = 允许；关 = 关闭（新系统可能受保护）",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"搜索云内容", L"开 = 允许；关 = 关闭（可能受保护）",
      true, CFM_NONE, false, false, false },
    { L"隐私与广告", L"搜索使用定位", L"开 = 允许；关 = 关闭（可能受保护）",
      true, CFM_NONE, false, false, false },

    /* 性能与服务 */
    { L"性能与服务", L"高性能电源计划", L"开 = 高性能；关 = 切回平衡",
      false, CFM_NONE, true, false, false },
    { L"性能与服务", L"休眠", L"开 = 启用休眠；关 = 关闭休眠并删除 hiberfil.sys",
      true, CFM_NONE, true, false, false },
    { L"性能与服务", L"遥测服务 DiagTrack", L"开 = 正常运行；关 = 停止并禁用",
      true, CFM_NONE, true, false, false },
    { L"性能与服务", L"推送服务 dmwappushservice", L"开 = 正常运行；关 = 停止并禁用",
      true, CFM_NONE, true, false, false },
    { L"性能与服务", L"UWP 后台应用", L"开 = 允许后台运行；关 = 限制后台",
      true, CFM_NONE, false, false, false },
    { L"性能与服务", L"Xbox 游戏栏", L"开 = 启用；关 = 关闭",
      true, CFM_NONE, false, false, false },
    { L"性能与服务", L"GameDVR 录屏", L"开 = 启用录制；关 = 关闭",
      true, CFM_NONE, false, false, false },
    { L"性能与服务", L"OneDrive 开机自启", L"开 = 登录自动启动；关 = 移除自启",
      true, CFM_NONE, false, false, false },
    { L"性能与服务", L"窗口动画", L"开 = 启用动画；关 = 关闭动画",
      true, CFM_NONE, false, true, false },
    { L"性能与服务", L"菜单弹出延迟", L"开 = 默认延迟 400ms；关 = 立即弹出 0ms",
      true, CFM_NONE, false, true, false },

    /* 系统与安全 */
    { L"系统与安全", L"更新时自动重启", L"开 = 允许更新后自动重启；关 = 禁止自动重启",
      true, CFM_NONE, true, false, false },
    { L"系统与安全", L"Windows 防火墙", L"开 = 防火墙开启；关 = 关闭（关前会确认）",
      true, CFM_FIREWALL, true, false, false },
    { L"系统与安全", L"Microsoft Defender 实时防护", L"开 = 实时防护开启；关 = 通过策略关闭（关前会确认）",
      true, CFM_DEFENDER, true, false, false },

    /* 虚拟内存与文件夹迁移 */
    { L"虚拟内存与文件夹迁移", L"虚拟内存使用指定盘", L"用右上角盘符 / 初始 MB / 最大 MB；开 = 按参数设置",
      false, CFM_NONE, true, false, false },
    { L"虚拟内存与文件夹迁移", L"桌面 / 文档 / 下载位置", L"用右上角目标路径；开 = 迁移到指定目录，关 = 恢复默认",
      false, CFM_MIGRATE, false, true, false },

    /* 预装应用 */
    { L"预装应用与外观", L"卸载预装推广应用", L"点右侧「配置」自选应用；开 = 执行卸载（先确认，不可撤销）",
      false, CFM_UNINSTALL, true, false, true },
    /* 显示文件扩展名：分组仍归「文件资源管理器」，显示时会自动排到该组里 */
    { L"文件资源管理器", L"显示文件扩展名", L"开 = 显示扩展名；关 = 隐藏已知文件类型的扩展名",
      true, CFM_NONE, false, true, false },

    /* 收尾：不在左侧列表显示，由右侧「重启资源管理器」按钮调用 */
    { nullptr, L"重启资源管理器", L"点右侧按钮执行",
      false, CFM_NONE, false, false, false },
};
static_assert(sizeof(ITEMS) / sizeof(ITEMS[0]) == IT_COUNT, "ITEMS 条目数与 engine.h 不一致");

/* --------------------------------------------------------------- 各项执行 */
bool RunItem(int index, const Params &p)
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const wchar_t *cdm =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
    const wchar_t *search = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Search";
    switch (index) {
    case IT_EXPLORER_THISPC:      return ApplyDword(adv, L"LaunchTo", 1);
    case IT_EXPLORER_HIDDEN:      return ApplyDword(adv, L"Hidden", 1);
    case IT_EXPLORER_LINK: {
        DWORD zero = 0;
        if (RegBin(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer", L"link",
                   (const BYTE *)&zero, sizeof(zero))) {
            logMsg(LV_OK, L"  link = 0（取消快捷方式后缀）");
            return true;
        }
        logMsg(LV_FAIL, L"  link: 写入失败");
        return false;
    }

    case IT_TASKBAR_SEARCH:       return ApplyDword(adv, L"SearchboxTaskbarMode", 0);
    case IT_TASKBAR_WIDGETS_DA: {
        bool ok = ApplyDword(adv, L"TaskbarDa", 0, true);
        ApplyDword(adv, L"TaskbarWidgets", 0, true);
        return ok;
    }
    case IT_TASKBAR_WIDGETS:      return ApplyDword(adv, L"TaskbarWidgets", 0);
    case IT_TASKBAR_CHAT:         return ApplyDword(adv, L"TaskbarMn", 0);
    case IT_TASKBAR_VIEW:         return ApplyDword(adv, L"TaskbarSd", 0);
    case IT_TASKBAR_COPILOT_BTN:  return ApplyDword(adv, L"ShowCopilotButton", 0);
    case IT_TASKBAR_START_TRACK:  return ApplyDword(adv, L"Start_TrackProgs", 0);
    case IT_TASKBAR_START_RECENT: return ApplyDword(adv, L"Start_ShowRecentDocs", 0);
    case IT_TASKBAR_FEEDS:
        return ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Feeds",
                          L"ShellFeedsTaskbarViewMode", 2, true);
    case IT_TASKBAR_COPILOT_POLICY:
        return ApplyDword(L"HKCU\\Software\\Policies\\Microsoft\\Windows\\WindowsCopilot",
                          L"AllowWindowsCopilot", 0);
    case IT_TASKBAR_COMBINE:      return StepTaskbarCombined();

    case IT_PRIVACY_ADID: {
        bool ok = ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                             L"Enabled", 0);
        ok = ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                        L"RegisteredByUser", 0) && ok;
        return ok;
    }
    case IT_PRIVACY_ACTIVITY:
        return ApplyDword(adv, L"ActivityHistoryEnabled", 0);
    case IT_PRIVACY_DIAG:
        return ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Diagnostics",
                          L"DiagnosticsLevel", 0);
    case IT_PRIVACY_INPUT:
        return ApplyDword(L"HKCU\\Software\\Microsoft\\Input\\Settings", L"IsExpansionEnabled", 0);
    case IT_PRIVACY_SUGGEST: {
        const wchar_t *names[] = {
            L"SubscribedContent-338388Enabled",
            L"SubscribedContent-338389Enabled",
            L"SubscribedContent-310093Enabled",
            L"SubscribedContent-353698Enabled",
            L"SubscribedContent-353694Enabled",
            L"SystemSettingsSuggestionsEnabled",
            L"SoftLandingEnabled",
        };
        bool ok = true;
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
            ok = ApplyDword(cdm, names[i], 0) && ok;
        return ok;
    }
    case IT_PRIVACY_LOCKSCREEN: {
        bool ok = ApplyDword(cdm, L"RotatingLockScreenEnabled", 0);
        ok = ApplyDword(cdm, L"RotatingLockScreenOverlayEnabled", 0) && ok;
        return ok;
    }
    case IT_PRIVACY_SILENT_APPS:
        return ApplyDword(cdm, L"SilentInstalledAppsEnabled", 0);
    case IT_PRIVACY_SYNC_NOTIFY:
        return ApplyDword(adv, L"ShowSyncProviderNotifications", 0);
    case IT_PRIVACY_BING:
        return ApplyDword(search, L"BingSearchEnabled", 0, true);
    case IT_PRIVACY_CLOUD:
        return ApplyDword(search, L"AllowSearchToUseCloud", 0, true);
    case IT_PRIVACY_LOCATION:
        return ApplyDword(search, L"AllowSearchToUseLocation", 0, true);

    case IT_PERF_POWER_PLAN:      return StepPowerPlan();
    case IT_PERF_HIBERNATE:       return StepHibernate();
    case IT_PERF_DIAGTRACK:       return StepDisableService(L"DiagTrack");
    case IT_PERF_DMAPUSH:         return StepDisableService(L"dmwappushservice");
    case IT_PERF_UWP_BG: {
        const wchar_t *bg =
            L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications";
        DWORD cur = 0;
        if (RegGetDword(bg, L"GlobalUserDisabled", &cur) && cur == 1) {
            logMsg(LV_OK, L"  UWP 后台限制已开启，跳过");
            return true;
        }
        if (RegDword(bg, L"GlobalUserDisabled", 1)) {
            logMsg(LV_OK, L"  限制 UWP 后台");
            return true;
        }
        logMsg(LV_WARN, L"  UWP 后台: 写入失败");
        return false;
    }
    case IT_PERF_GAMEBAR: {
        bool ok = RegDword(L"HKCU\\Software\\Microsoft\\GameBar", L"UseNexusForGameBarEnabled", 0);
        RegDword(L"HKCU\\Software\\Microsoft\\GameBar", L"ShowStartupPanel", 0);
        logMsg(ok ? LV_OK : LV_FAIL, ok ? L"  游戏栏已关闭" : L"  游戏栏: 写入失败");
        return ok;
    }
    case IT_PERF_GAMEDVR: {
        bool ok = RegDword(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", 0);
        ok = RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
                      L"AppCaptureEnabled", 0) && ok;
        logMsg(ok ? LV_OK : LV_FAIL, ok ? L"  GameDVR 录制已关闭" : L"  GameDVR: 写入失败");
        return ok;
    }
    case IT_PERF_ONEDRIVE:        return StepOneDriveAutostart();
    case IT_PERF_ANIMATION:       return StepAnimations();
    case IT_PERF_MENU_DELAY:      return StepMenuDelay();

    case IT_SYS_NO_REBOOT:        return StepNoReboot();
    case IT_SYS_FIREWALL:         return StepFirewall();
    case IT_SYS_DEFENDER:         return StepDefender();

    case IT_MEM_PAGEFILE:         return StepPagefile(p);
    case IT_MEM_MIGRATE:          return StepMigrate(p);

    case IT_APPS_UNINSTALL:       return StepUninstall(p);
    case IT_APPS_HIDE_EXT:        return StepHideExtensions();

    case IT_LAST_RESTART_EXPLORER: return StepRestartExplorer();

    default:
        logMsg(LV_FAIL, Fmt(L"未知优化项: %d", index));
        return false;
    }
}

/* ============================================================================
 *  开关式即时生效：修改前备份 / 关闭时还原
 *  备份存于 HKCU\Software\QingYan\Optimize\Backup\<项>，每项若干条字符串：
 *    A|注册表路径|值名                      修改前该值不存在，关闭时删除
 *    S|注册表路径|值名|类型|十六进制原数据    修改前该值存在，关闭时写回原数据
 *  服务类同时存一条 DWORD：svcstart = 修改前的启动类型
 * ==========================================================================*/
struct RegRef {
    const wchar_t *path;
    const wchar_t *name;
};

static std::wstring BackupKeyPath(int item)
{
    return std::wstring(L"Software\\QingYan\\Optimize\\Backup\\") + std::to_wstring(item);
}

static std::wstring StateKeyPath()
{
    return L"Software\\QingYan\\Optimize\\State";
}

static bool MarkApplied(int item, bool on)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, StateKeyPath().c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    wchar_t nm[24];
    swprintf(nm, 24, L"i%d", item);
    LONG r;
    if (on) {
        DWORD v = 1;
        r = RegSetValueExW(k, nm, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    } else {
        r = RegDeleteValueW(k, nm);
    }
    RegCloseKey(k);
    return on ? (r == ERROR_SUCCESS) : (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
}

bool IsItemApplied(int index)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, StateKeyPath().c_str(), 0, KEY_QUERY_VALUE, &k) !=
        ERROR_SUCCESS)
        return false;
    wchar_t nm[24];
    swprintf(nm, 24, L"i%d", index);
    DWORD v = 0, sz = sizeof(v), type = 0;
    bool on = RegQueryValueExW(k, nm, nullptr, &type, (BYTE *)&v, &sz) == ERROR_SUCCESS &&
              type == REG_DWORD && v == 1;
    RegCloseKey(k);
    return on;
}

static std::wstring HexOf(const BYTE *b, DWORD n)
{
    static const wchar_t *H = L"0123456789ABCDEF";
    std::wstring s;
    for (DWORD i = 0; i < n; i++) {
        s.push_back(H[b[i] >> 4]);
        s.push_back(H[b[i] & 15]);
    }
    return s;
}

static bool Unhex(const std::wstring &h, std::vector<BYTE> *out)
{
    if (h.size() % 2 != 0) return false;
    out->clear();
    out->reserve(h.size() / 2);
    for (size_t i = 0; i + 1 < h.size(); i += 2) {
        int a, b;
        wchar_t ca = h[i], cb = h[i + 1];
        if (ca >= L'0' && ca <= L'9') a = (int)(ca - L'0');
        else if (ca >= L'A' && ca <= L'F') a = (int)(ca - L'A') + 10;
        else if (ca >= L'a' && ca <= L'f') a = (int)(ca - L'a') + 10;
        else return false;
        if (cb >= L'0' && cb <= L'9') b = (int)(cb - L'0');
        else if (cb >= L'A' && cb <= L'F') b = (int)(cb - L'A') + 10;
        else if (cb >= L'a' && cb <= L'f') b = (int)(cb - L'a') + 10;
        else return false;
        out->push_back((BYTE)((a << 4) | b));
    }
    return true;
}

/* 读取一个注册表值的原始数据；键/值不存在时 exists=false 且返回 true */
static bool ReadRawVal(const std::wstring &path, const wchar_t *name, DWORD *type,
                       std::vector<BYTE> *data, bool *exists)
{
    *exists = false;
    *type = 0;
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegOpenKeyExW(hive, sub.c_str(), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return true;
    DWORD ty = 0, sz = 0;
    LONG r = RegQueryValueExW(k, name, nullptr, &ty, nullptr, &sz);
    if (r == ERROR_FILE_NOT_FOUND) {
        RegCloseKey(k);
        return true;
    }
    if (r != ERROR_SUCCESS && r != ERROR_MORE_DATA) {
        RegCloseKey(k);
        return false;
    }
    data->assign((size_t)sz + 2, 0);
    DWORD got = sz;
    r = RegQueryValueExW(k, name, nullptr, &ty, data->data(), &got);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS) return false;
    data->resize((size_t)got);
    *type = ty;
    *exists = true;
    return true;
}

/* 把一组注册表值的原状态备份起来（已有同名备份不覆盖，保留最原始的值） */
static bool BackupRegList(int item, const RegRef *refs, size_t n)
{
    if (n == 0) return true;
    std::wstring key = BackupKeyPath(item);
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0,
                        KEY_READ | KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &k, nullptr) !=
        ERROR_SUCCESS)
        return false;

    std::vector<std::wstring> have;
    for (DWORD idx = 0;; idx++) {
        wchar_t nm[32];
        DWORD nl = 32, ty = 0;
        BYTE buf[4096];
        DWORD bl = sizeof(buf);
        if (RegEnumValueW(k, idx, nm, &nl, nullptr, &ty, buf, &bl) != ERROR_SUCCESS) break;
        if (ty == REG_SZ) {
            std::wstring s((const wchar_t *)buf, bl / sizeof(wchar_t));
            while (!s.empty() && s.back() == L'\0') s.pop_back();
            have.push_back(s);
        }
    }

    bool ok = true;
    int next = (int)have.size();
    for (size_t i = 0; i < n; i++) {
        std::wstring headS = std::wstring(L"S|") + refs[i].path + L"|" + refs[i].name + L"|";
        std::wstring headA = std::wstring(L"A|") + refs[i].path + L"|" + refs[i].name;
        bool dup = false;
        for (size_t j = 0; j < have.size() && !dup; j++) {
            if (have[j].compare(0, headS.size(), headS) == 0 || have[j] == headA) dup = true;
        }
        if (dup) continue;
        DWORD ty = 0;
        std::vector<BYTE> data;
        bool exists = false;
        if (!ReadRawVal(refs[i].path, refs[i].name, &ty, &data, &exists)) {
            ok = false;
            continue;
        }
        std::wstring entry;
        if (!exists) {
            entry = headA;
        } else {
            entry = headS + std::to_wstring((unsigned long)ty) + L"|" +
                    HexOf(data.data(), (DWORD)data.size());
        }
        wchar_t nm[32];
        swprintf(nm, 32, L"v%d", next++);
        if (RegSetValueExW(k, nm, 0, REG_SZ, (const BYTE *)entry.c_str(),
                           (DWORD)((entry.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
            ok = false;
    }
    RegCloseKey(k);
    return ok;
}

static void DeleteBackupKey(int item)
{
    std::wstring full = std::wstring(L"Software\\QingYan\\Optimize\\Backup\\") +
                        std::to_wstring(item);
    RegDeleteTreeW(HKEY_CURRENT_USER, full.c_str());
}

/* 按备份还原并删除备份键；hadAny 表示是否真的还原过内容 */
static bool RestoreRegList(int item, bool *hadAny)
{
    *hadAny = false;
    HKEY k = nullptr;
    std::wstring key = BackupKeyPath(item);
    bool ok = true;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        for (DWORD idx = 0;; idx++) {
            wchar_t nm[32];
            DWORD nl = 32, ty = 0;
            wchar_t buf[8192];
            DWORD bl = sizeof(buf);
            if (RegEnumValueW(k, idx, nm, &nl, nullptr, &ty, (LPBYTE)buf, &bl) != ERROR_SUCCESS) break;
            if (ty != REG_SZ) continue;   /* 跳过 svcstart 等辅助值 */
            std::wstring s(buf, bl / sizeof(wchar_t));
            while (!s.empty() && s.back() == L'\0') s.pop_back();
            std::vector<std::wstring> parts;
            size_t p = 0;
            for (;;) {
                size_t c = s.find(L'|', p);
                parts.push_back(s.substr(p, c == std::wstring::npos ? std::wstring::npos : c - p));
                if (c == std::wstring::npos) break;
                p = c + 1;
            }
            if (parts.size() == 3 && parts[0] == L"A") {
                RegDeleteVal(parts[1].c_str(), parts[2].c_str());
                *hadAny = true;
            } else if (parts.size() == 5 && parts[0] == L"S") {
                std::vector<BYTE> data;
                if (!Unhex(parts[4], &data)) {
                    ok = false;
                    continue;
                }
                DWORD t = (DWORD)wcstoul(parts[3].c_str(), nullptr, 10);
                static const BYTE emptyBuf[4] = { 0, 0, 0, 0 };
                const void *ptr = data.empty() ? (const void *)emptyBuf : (const void *)data.data();
                if (!RegSet(parts[1].c_str(), parts[2].c_str(), t, ptr, (DWORD)data.size()))
                    ok = false;
                *hadAny = true;
            }
        }
        RegCloseKey(k);
    }
    DeleteBackupKey(item);
    return ok;
}

static bool BackupDwordVal(int item, const wchar_t *name, DWORD v)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, BackupKeyPath(item).c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    DWORD out = 0, sz = sizeof(out), ty = 0;
    if (RegQueryValueExW(k, name, nullptr, &ty, (BYTE *)&out, &sz) == ERROR_SUCCESS &&
        ty == REG_DWORD) {
        RegCloseKey(k);
        return true;   /* 已有备份，保留原始值 */
    }
    LONG r = RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static bool ReadBackupDword(int item, const wchar_t *name, DWORD *out)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, BackupKeyPath(item).c_str(), 0, KEY_QUERY_VALUE, &k) !=
        ERROR_SUCCESS)
        return false;
    DWORD v = 0, sz = sizeof(v), ty = 0;
    bool ok = RegQueryValueExW(k, name, nullptr, &ty, (BYTE *)&v, &sz) == ERROR_SUCCESS &&
              ty == REG_DWORD;
    RegCloseKey(k);
    if (ok) *out = v;
    return ok;
}

/* 每个开关项会改写的注册表值清单（开启前按此备份，关闭时按此还原） */
static void CollectRefs(int item, std::vector<RegRef> &refs)
{
    static const wchar_t *ADV =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    static const wchar_t *EXP = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer";
    static const wchar_t *CDM =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
    static const wchar_t *SRCH = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Search";
    static const wchar_t *ADI =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo";
    static const wchar_t *FEEDS = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Feeds";
    static const wchar_t *BGP =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications";
    static const wchar_t *MM =
        L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    static const wchar_t *USF =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";
    auto add = [&](const wchar_t *p, const wchar_t *n) {
        RegRef r;
        r.path = p;
        r.name = n;
        refs.push_back(r);
    };
    switch (item) {
    case IT_EXPLORER_THISPC:      add(ADV, L"LaunchTo"); break;
    case IT_EXPLORER_HIDDEN:      add(ADV, L"Hidden"); break;
    case IT_EXPLORER_LINK:        add(EXP, L"link"); break;

    case IT_TASKBAR_SEARCH:       add(ADV, L"SearchboxTaskbarMode"); break;
    case IT_TASKBAR_WIDGETS_DA:
        add(ADV, L"TaskbarDa");
        add(ADV, L"TaskbarWidgets");
        break;
    case IT_TASKBAR_WIDGETS:      add(ADV, L"TaskbarWidgets"); break;
    case IT_TASKBAR_CHAT:         add(ADV, L"TaskbarMn"); break;
    case IT_TASKBAR_VIEW:         add(ADV, L"TaskbarSd"); break;
    case IT_TASKBAR_COPILOT_BTN:  add(ADV, L"ShowCopilotButton"); break;
    case IT_TASKBAR_START_TRACK:  add(ADV, L"Start_TrackProgs"); break;
    case IT_TASKBAR_START_RECENT: add(ADV, L"Start_ShowRecentDocs"); break;
    case IT_TASKBAR_FEEDS:        add(FEEDS, L"ShellFeedsTaskbarViewMode"); break;
    case IT_TASKBAR_COPILOT_POLICY:
        add(L"HKCU\\Software\\Policies\\Microsoft\\Windows\\WindowsCopilot", L"AllowWindowsCopilot");
        break;
    case IT_TASKBAR_COMBINE:      add(ADV, L"TaskbarGlomLevel"); break;

    case IT_PRIVACY_ADID:
        add(ADI, L"Enabled");
        add(ADI, L"RegisteredByUser");
        break;
    case IT_PRIVACY_ACTIVITY:     add(ADV, L"ActivityHistoryEnabled"); break;
    case IT_PRIVACY_DIAG:
        add(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Diagnostics", L"DiagnosticsLevel");
        break;
    case IT_PRIVACY_INPUT:
        add(L"HKCU\\Software\\Microsoft\\Input\\Settings", L"IsExpansionEnabled");
        break;
    case IT_PRIVACY_SUGGEST:
        add(CDM, L"SubscribedContent-338388Enabled");
        add(CDM, L"SubscribedContent-338389Enabled");
        add(CDM, L"SubscribedContent-310093Enabled");
        add(CDM, L"SubscribedContent-353698Enabled");
        add(CDM, L"SubscribedContent-353694Enabled");
        add(CDM, L"SystemSettingsSuggestionsEnabled");
        add(CDM, L"SoftLandingEnabled");
        break;
    case IT_PRIVACY_LOCKSCREEN:
        add(CDM, L"RotatingLockScreenEnabled");
        add(CDM, L"RotatingLockScreenOverlayEnabled");
        break;
    case IT_PRIVACY_SILENT_APPS:  add(CDM, L"SilentInstalledAppsEnabled"); break;
    case IT_PRIVACY_SYNC_NOTIFY:  add(ADV, L"ShowSyncProviderNotifications"); break;
    case IT_PRIVACY_BING:         add(SRCH, L"BingSearchEnabled"); break;
    case IT_PRIVACY_CLOUD:        add(SRCH, L"AllowSearchToUseCloud"); break;
    case IT_PRIVACY_LOCATION:     add(SRCH, L"AllowSearchToUseLocation"); break;

    case IT_PERF_UWP_BG:          add(BGP, L"GlobalUserDisabled"); break;
    case IT_PERF_GAMEBAR:
        add(L"HKCU\\Software\\Microsoft\\GameBar", L"UseNexusForGameBarEnabled");
        add(L"HKCU\\Software\\Microsoft\\GameBar", L"ShowStartupPanel");
        break;
    case IT_PERF_GAMEDVR:
        add(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled");
        add(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR", L"AppCaptureEnabled");
        break;
    case IT_PERF_ONEDRIVE:
        add(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"OneDrive");
        break;
    case IT_PERF_ANIMATION:
        add(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate");
        break;
    case IT_PERF_MENU_DELAY:      add(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay"); break;

    case IT_SYS_NO_REBOOT:
        add(L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU",
            L"NoAutoRebootWithLoggedOnUsers");
        break;
    case IT_SYS_DEFENDER: {
        const wchar_t *pol = L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender";
        const wchar_t *rt =
            L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection";
        add(pol, L"DisableAntiSpyware");
        add(pol, L"DisableAntiVirus");
        add(pol, L"DisableRealtimeMonitoring");
        add(pol, L"DisableSpecialRunningModes");
        add(pol, L"DisableRoutinelyTakingAction");
        add(rt, L"DisableBehaviorMonitoring");
        add(rt, L"DisableOnAccessProtection");
        add(rt, L"DisableScanOnRealtimeEnable");
        add(rt, L"DisableRealtimeMonitoring");
        break;
    }

    case IT_MEM_PAGEFILE:
        add(MM, L"PagingFiles");
        add(MM, L"AutomaticManagedPagefile");
        break;
    case IT_MEM_MIGRATE:
        add(USF, L"Desktop");
        add(USF, L"Personal");
        add(USF, L"{374DE290-123F-4565-9164-39C4925E467B}");
        break;

    case IT_APPS_HIDE_EXT:        add(ADV, L"HideFileExt"); break;
    default: break;
    }
}

/* ============================================================================
 *  真实状态探测：直接读取当前系统设置判断该项现在是否处于「已优化」状态
 * ==========================================================================*/
static bool DwIs(const wchar_t *path, const wchar_t *name, DWORD target)
{
    DWORD v = 0;
    return RegGetDword(path, name, &v) && v == target;
}

static bool SzIs(const wchar_t *path, const wchar_t *name, const wchar_t *target)
{
    std::wstring s;
    return RegGetStr(path, name, &s) && s == target;
}

/* 值不存在或等于 0 / 空都算「未启用」 */
static bool StrMissingOrEmpty(const wchar_t *path, const wchar_t *name)
{
    std::wstring s;
    return !RegGetStr(path, name, &s) || s.empty();
}

static wchar_t SystemDriveLetter()
{
    wchar_t win[MAX_PATH] = { 0 };
    GetWindowsDirectoryW(win, MAX_PATH);
    if (win[0] && win[1] == L':') return (wchar_t)towupper(win[0]);
    return L'C';
}

static bool DetectFirewallOff()
{
    CmdOut cur = RunCmd(L"netsh advfirewall show allprofiles state");
    bool anyOn = false, anyOff = false;
    size_t pos = 0;
    const std::wstring &o = cur.out;
    while (pos <= o.size()) {
        size_t nl = o.find(L'\n', pos);
        std::wstring line = o.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        size_t i = 0;
        while (i < line.size()) {
            while (i < line.size() && iswspace(line[i])) i++;
            size_t j = i;
            while (j < line.size() && !iswspace(line[j])) j++;
            if (j > i) {
                std::wstring w = Lower(line.substr(i, j - i));
                while (!w.empty() && (w.back() == L'.' || w.back() == L':' || w.back() == L'\r'))
                    w.pop_back();
                if (w == L"on" || w == L"启用") anyOn = true;
                else if (w == L"off" || w == L"关闭") anyOff = true;
            }
            i = j;
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    return cur.code == 0 && anyOff && !anyOn;
}


bool DetectItemState(int index)
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const wchar_t *cdm =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
    const wchar_t *search = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Search";
    const wchar_t *mm =
        L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    const wchar_t *usf =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";

    switch (index) {
    case IT_EXPLORER_THISPC:      return DwIs(adv, L"LaunchTo", 1);
    case IT_EXPLORER_HIDDEN:      return DwIs(adv, L"Hidden", 1);
    case IT_EXPLORER_LINK: {
        DWORD ty = 0;
        std::vector<BYTE> data;
        bool exists = false;
        if (!ReadRawVal(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer", L"link",
                        &ty, &data, &exists) || !exists || data.size() < 4)
            return false;
        DWORD v = 0;
        memcpy(&v, data.data(), 4);
        return v == 0;
    }

    case IT_TASKBAR_SEARCH:       return DwIs(adv, L"SearchboxTaskbarMode", 0);
    case IT_TASKBAR_WIDGETS_DA:
        return DwIs(adv, L"TaskbarDa", 0) && DwIs(adv, L"TaskbarWidgets", 0);
    case IT_TASKBAR_WIDGETS:      return DwIs(adv, L"TaskbarWidgets", 0);
    case IT_TASKBAR_CHAT:         return DwIs(adv, L"TaskbarMn", 0);
    case IT_TASKBAR_VIEW:         return DwIs(adv, L"TaskbarSd", 0);
    case IT_TASKBAR_COPILOT_BTN:  return DwIs(adv, L"ShowCopilotButton", 0);
    case IT_TASKBAR_START_TRACK:  return DwIs(adv, L"Start_TrackProgs", 0);
    case IT_TASKBAR_START_RECENT: return DwIs(adv, L"Start_ShowRecentDocs", 0);
    case IT_TASKBAR_FEEDS:
        return DwIs(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Feeds",
                    L"ShellFeedsTaskbarViewMode", 2);
    case IT_TASKBAR_COPILOT_POLICY:
        return DwIs(L"HKCU\\Software\\Policies\\Microsoft\\Windows\\WindowsCopilot",
                    L"AllowWindowsCopilot", 0);
    case IT_TASKBAR_COMBINE:
        if (IsWin11Build()) return false;   /* Win11 任务栏固定合并，此项不适用 */
        return DwIs(adv, L"TaskbarGlomLevel", 0);

    case IT_PRIVACY_ADID:
        return DwIs(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                    L"Enabled", 0);
    case IT_PRIVACY_ACTIVITY:     return DwIs(adv, L"ActivityHistoryEnabled", 0);
    case IT_PRIVACY_DIAG:
        return DwIs(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Diagnostics",
                    L"DiagnosticsLevel", 0);
    case IT_PRIVACY_INPUT:
        return DwIs(L"HKCU\\Software\\Microsoft\\Input\\Settings", L"IsExpansionEnabled", 0);
    case IT_PRIVACY_SUGGEST: {
        const wchar_t *names[] = {
            L"SubscribedContent-338388Enabled", L"SubscribedContent-338389Enabled",
            L"SubscribedContent-310093Enabled", L"SubscribedContent-353698Enabled",
            L"SubscribedContent-353694Enabled", L"SystemSettingsSuggestionsEnabled",
            L"SoftLandingEnabled",
        };
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
            if (!DwIs(cdm, names[i], 0)) return false;
        return true;
    }
    case IT_PRIVACY_LOCKSCREEN:
        return DwIs(cdm, L"RotatingLockScreenEnabled", 0) &&
               DwIs(cdm, L"RotatingLockScreenOverlayEnabled", 0);
    case IT_PRIVACY_SILENT_APPS:  return DwIs(cdm, L"SilentInstalledAppsEnabled", 0);
    case IT_PRIVACY_SYNC_NOTIFY:  return DwIs(adv, L"ShowSyncProviderNotifications", 0);
    case IT_PRIVACY_BING:         return DwIs(search, L"BingSearchEnabled", 0);
    case IT_PRIVACY_CLOUD:        return DwIs(search, L"AllowSearchToUseCloud", 0);
    case IT_PRIVACY_LOCATION:     return DwIs(search, L"AllowSearchToUseLocation", 0);

    case IT_PERF_POWER_PLAN: {
        CmdOut act = RunCmd(L"powercfg /getactivescheme");
        std::wstring lower = Lower(act.out);
        return lower.find(L"8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c") != std::wstring::npos ||
               act.out.find(L"高性能") != std::wstring::npos ||
               lower.find(L"high performance") != std::wstring::npos;
    }
    case IT_PERF_HIBERNATE:
        return DwIs(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Power", L"HibernateEnabled", 0);
    case IT_PERF_DIAGTRACK: {
        DWORD st = 0;
        return SvcQueryStart(L"DiagTrack", &st) && st == SERVICE_DISABLED;
    }
    case IT_PERF_DMAPUSH: {
        DWORD st = 0;
        return SvcQueryStart(L"dmwappushservice", &st) && st == SERVICE_DISABLED;
    }
    case IT_PERF_UWP_BG:
        return DwIs(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications",
                    L"GlobalUserDisabled", 1);
    case IT_PERF_GAMEBAR:
        return DwIs(L"HKCU\\Software\\Microsoft\\GameBar", L"UseNexusForGameBarEnabled", 0);
    case IT_PERF_GAMEDVR:
        return DwIs(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", 0) &&
               DwIs(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
                    L"AppCaptureEnabled", 0);
    case IT_PERF_ONEDRIVE:
        return StrMissingOrEmpty(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                                 L"OneDrive");
    case IT_PERF_ANIMATION:
        return SzIs(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", L"0");
    case IT_PERF_MENU_DELAY: {
        std::wstring s;
        return RegGetStr(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay", &s) &&
               (s == L"0" || s == L"20");
    }

    case IT_SYS_NO_REBOOT:
        return DwIs(L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU",
                    L"NoAutoRebootWithLoggedOnUsers", 1);
    case IT_SYS_FIREWALL:         return DetectFirewallOff();
    case IT_SYS_DEFENDER: {
        const wchar_t *pol = L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender";
        const wchar_t *rt =
            L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection";
        return DwIs(pol, L"DisableAntiSpyware", 1) && DwIs(pol, L"DisableAntiVirus", 1) &&
               DwIs(pol, L"DisableRealtimeMonitoring", 1) && DwIs(pol, L"DisableSpecialRunningModes", 1) &&
               DwIs(pol, L"DisableRoutinelyTakingAction", 1) && DwIs(rt, L"DisableBehaviorMonitoring", 1) &&
               DwIs(rt, L"DisableOnAccessProtection", 1) && DwIs(rt, L"DisableScanOnRealtimeEnable", 1) &&
               DwIs(rt, L"DisableRealtimeMonitoring", 1);
    }

    case IT_MEM_PAGEFILE: {
        if (!DwIs(mm, L"AutomaticManagedPagefile", 0)) return false;
        std::vector<std::wstring> list;
        if (!RegGetMulti(mm, L"PagingFiles", &list)) return false;
        wchar_t sys = SystemDriveLetter();
        for (size_t i = 0; i < list.size(); i++) {
            if (!list[i].empty() && (wchar_t)towupper(list[i][0]) != sys) return true;
        }
        return false;
    }
    case IT_MEM_MIGRATE: {
        const wchar_t *names[] = { L"Desktop", L"Personal",
                                   L"{374DE290-123F-4565-9164-39C4925E467B}" };
        wchar_t sys = SystemDriveLetter();
        for (size_t i = 0; i < 3; i++) {
            std::wstring v;
            if (RegGetStr(usf, names[i], &v) && v.size() >= 3 && iswalpha(v[0]) &&
                v[1] == L':' && (wchar_t)towupper(v[0]) != sys)
                return true;
        }
        return false;
    }

    case IT_APPS_UNINSTALL:       return IsItemApplied(index);
    case IT_APPS_HIDE_EXT:        return DwIs(adv, L"HideFileExt", 1);
    case IT_LAST_RESTART_EXPLORER: return false;
    default:                      return false;
    }
}

/* 没有备份（系统本来就是被旧版本改过、或本来就在优化态）时，关闭开关写回 Windows 默认值 */
static bool DelVal(const wchar_t *path, const wchar_t *name)
{
    HKEY hive = nullptr;
    std::wstring sub;
    if (!SplitHive(path, &hive, &sub)) return false;
    HKEY k = nullptr;
    if (RegOpenKeyExW(hive, sub.c_str(), 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS)
        return true;   /* 键不存在 = 值本来就不存在 */
    LONG r = RegDeleteValueW(k, name);
    RegCloseKey(k);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

static bool ApplyOffDefaults(int index, const Params &p)
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const wchar_t *cdm =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
    const wchar_t *search = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Search";
    bool ok = true;
    switch (index) {
    case IT_EXPLORER_THISPC:      RegDword(adv, L"LaunchTo", 2); break;
    case IT_EXPLORER_HIDDEN:      RegDword(adv, L"Hidden", 0); break;
    case IT_EXPLORER_LINK:
        DelVal(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer", L"link");
        break;

    case IT_TASKBAR_SEARCH:       RegDword(adv, L"SearchboxTaskbarMode", 1); break;
    case IT_TASKBAR_WIDGETS_DA:
        RegDword(adv, L"TaskbarDa", 1);
        DelVal(adv, L"TaskbarWidgets");
        break;
    case IT_TASKBAR_WIDGETS:      DelVal(adv, L"TaskbarWidgets"); break;
    case IT_TASKBAR_CHAT:         RegDword(adv, L"TaskbarMn", 1); break;
    case IT_TASKBAR_VIEW:         RegDword(adv, L"TaskbarSd", 1); break;
    case IT_TASKBAR_COPILOT_BTN:  RegDword(adv, L"ShowCopilotButton", 1); break;
    case IT_TASKBAR_START_TRACK:  RegDword(adv, L"Start_TrackProgs", 1); break;
    case IT_TASKBAR_START_RECENT: RegDword(adv, L"Start_ShowRecentDocs", 1); break;
    case IT_TASKBAR_FEEDS:
        RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Feeds",
                 L"ShellFeedsTaskbarViewMode", 0);
        break;
    case IT_TASKBAR_COPILOT_POLICY:
        DelVal(L"HKCU\\Software\\Policies\\Microsoft\\Windows\\WindowsCopilot", L"AllowWindowsCopilot");
        break;
    case IT_TASKBAR_COMBINE:      RegDword(adv, L"TaskbarGlomLevel", 1); break;

    case IT_PRIVACY_ADID:
        RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                 L"Enabled", 1);
        RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                 L"RegisteredByUser", 1);
        break;
    case IT_PRIVACY_ACTIVITY:     RegDword(adv, L"ActivityHistoryEnabled", 1); break;
    case IT_PRIVACY_DIAG:
        RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Diagnostics",
                 L"DiagnosticsLevel", 1);
        break;
    case IT_PRIVACY_INPUT:
        RegDword(L"HKCU\\Software\\Microsoft\\Input\\Settings", L"IsExpansionEnabled", 1);
        break;
    case IT_PRIVACY_SUGGEST: {
        const wchar_t *names[] = {
            L"SubscribedContent-338388Enabled", L"SubscribedContent-338389Enabled",
            L"SubscribedContent-310093Enabled", L"SubscribedContent-353698Enabled",
            L"SubscribedContent-353694Enabled", L"SystemSettingsSuggestionsEnabled",
            L"SoftLandingEnabled",
        };
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
            RegDword(cdm, names[i], 1);
        break;
    }
    case IT_PRIVACY_LOCKSCREEN:
        RegDword(cdm, L"RotatingLockScreenEnabled", 1);
        RegDword(cdm, L"RotatingLockScreenOverlayEnabled", 1);
        break;
    case IT_PRIVACY_SILENT_APPS:  RegDword(cdm, L"SilentInstalledAppsEnabled", 1); break;
    case IT_PRIVACY_SYNC_NOTIFY:  RegDword(adv, L"ShowSyncProviderNotifications", 1); break;
    case IT_PRIVACY_BING:         RegDword(search, L"BingSearchEnabled", 1); break;
    case IT_PRIVACY_CLOUD:        RegDword(search, L"AllowSearchToUseCloud", 1); break;
    case IT_PRIVACY_LOCATION:     RegDword(search, L"AllowSearchToUseLocation", 1); break;

    case IT_PERF_UWP_BG:
        RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications",
                 L"GlobalUserDisabled", 0);
        break;
    case IT_PERF_GAMEBAR:
        RegDword(L"HKCU\\Software\\Microsoft\\GameBar", L"UseNexusForGameBarEnabled", 1);
        RegDword(L"HKCU\\Software\\Microsoft\\GameBar", L"ShowStartupPanel", 1);
        break;
    case IT_PERF_GAMEDVR:
        RegDword(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", 1);
        RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
                 L"AppCaptureEnabled", 1);
        break;
    case IT_PERF_ONEDRIVE: {
        wchar_t lad[MAX_PATH] = { 0 };
        GetEnvironmentVariableW(L"LOCALAPPDATA", lad, MAX_PATH);
        std::wstring exe = std::wstring(lad) + L"\\Microsoft\\OneDrive\\OneDrive.exe";
        if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            RegSz(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"OneDrive",
                  L"\"" + exe + L"\" /background");
        } else {
            logMsg(LV_WARN, L"  找不到本机 OneDrive.exe，未重建自启项（需要时请在 OneDrive 设置里开启）");
        }
        break;
    }
    case IT_PERF_ANIMATION:
        RegSz(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", L"1");
        break;
    case IT_PERF_MENU_DELAY:
        RegSz(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay", L"400");
        break;

    case IT_SYS_NO_REBOOT:
        DelVal(L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU",
               L"NoAutoRebootWithLoggedOnUsers");
        break;
    case IT_SYS_DEFENDER: {
        const wchar_t *pol = L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender";
        const wchar_t *rt =
            L"HKLM\\SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection";
        DelVal(pol, L"DisableAntiSpyware");
        DelVal(pol, L"DisableAntiVirus");
        DelVal(pol, L"DisableRealtimeMonitoring");
        DelVal(pol, L"DisableSpecialRunningModes");
        DelVal(pol, L"DisableRoutinelyTakingAction");
        DelVal(rt, L"DisableBehaviorMonitoring");
        DelVal(rt, L"DisableOnAccessProtection");
        DelVal(rt, L"DisableScanOnRealtimeEnable");
        DelVal(rt, L"DisableRealtimeMonitoring");
        break;
    }

    case IT_MEM_PAGEFILE:
        if (!RegDword(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management",
                      L"AutomaticManagedPagefile", 1)) {
            logMsg(LV_FAIL, L"  恢复自动管理页面文件失败（需要管理员权限）");
            return false;
        }
        logMsg(LV_OK, L"  页面文件 → 恢复由 Windows 自动管理（重启后生效）");
        break;
    case IT_MEM_MIGRATE: {
        const wchar_t *usf =
            L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";
        RegSz(usf, L"Desktop", L"%USERPROFILE%\\Desktop", REG_EXPAND_SZ);
        RegSz(usf, L"Personal", L"%USERPROFILE%\\Documents", REG_EXPAND_SZ);
        RegSz(usf, L"{374DE290-123F-4565-9164-39C4925E467B}", L"%USERPROFILE%\\Downloads",
              REG_EXPAND_SZ);
        if (!StepRestartExplorer())
            logMsg(LV_WARN, L"  注册表已恢复为默认路径，但资源管理器未能重启，重新登录后生效");
        break;
    }

    case IT_APPS_HIDE_EXT:        RegDword(adv, L"HideFileExt", 0); break;
    default: break;
    }
    (void)p;
    logMsg(LV_OK, L"  已恢复为 Windows 默认状态");
    return ok;
}

static bool IsServiceItem(int index)
{
    return index == IT_PERF_DIAGTRACK || index == IT_PERF_DMAPUSH;
}

/* 当前系统上该项是否适用：服务不存在 / Win11 已固定合并按钮的项不在界面显示 */
bool IsItemAvailable(int index)
{
    if (index < 0 || index >= IT_COUNT) return false;
    if (index == IT_PERF_DIAGTRACK) {
        DWORD st = 0;
        return SvcQueryStart(L"DiagTrack", &st);
    }
    if (index == IT_PERF_DMAPUSH) {
        DWORD st = 0;
        return SvcQueryStart(L"dmwappushservice", &st);
    }
    if (index == IT_TASKBAR_COMBINE) return !IsWin11Build();
    return true;
}

bool RunItemEnable(int index, const Params &p)
{
    if (index < 0 || index >= IT_COUNT) return false;
    if (index == IT_LAST_RESTART_EXPLORER) return StepRestartExplorer();

    bool was = IsItemApplied(index);
    std::vector<RegRef> refs;
    CollectRefs(index, refs);
    RegRef *refArr = refs.empty() ? nullptr : refs.data();
    size_t refN = refs.size();
    if (!was && refN > 0) {
        if (!BackupRegList(index, refArr, refN)) {
            logMsg(LV_FAIL, L"  保存修改前的注册表备份失败，已中止（未做任何修改）");
            return false;
        }
    }
    if (!was && IsServiceItem(index)) {
        const wchar_t *svc = (index == IT_PERF_DIAGTRACK) ? L"DiagTrack" : L"dmwappushservice";
        DWORD st = 0;
        if (SvcQueryStart(svc, &st)) BackupDwordVal(index, L"svcstart", st);
    }

    bool ok;
    if (index == IT_PERF_DIAGTRACK) ok = StepDisableService(L"DiagTrack");
    else if (index == IT_PERF_DMAPUSH) ok = StepDisableService(L"dmwappushservice");
    else ok = RunItem(index, p);

    if (ok) {
        MarkApplied(index, true);
        return true;
    }

    /* 首次开启失败：按备份回滚，保持系统原样 */
    if (!was) {
        if (IsServiceItem(index)) {
            DWORD st = 0;
            if (ReadBackupDword(index, L"svcstart", &st)) {
                const wchar_t *svc = (index == IT_PERF_DIAGTRACK) ? L"DiagTrack" : L"dmwappushservice";
                SvcSetStart(svc, st);
            }
        }
        if (refN > 0 || IsServiceItem(index)) {
            bool had = false;
            RestoreRegList(index, &had);
        }
        MarkApplied(index, false);
    }
    return false;
}

bool RunItemDisable(int index, const Params &p)
{
    (void)p;
    if (index < 0 || index >= IT_COUNT) return false;
    if (index == IT_LAST_RESTART_EXPLORER) return true;

    if (index == IT_APPS_UNINSTALL) {
        logMsg(LV_WARN, L"  卸载操作不可撤销：关闭开关不会恢复已卸载的应用，需要时请到 Microsoft Store 或 winget 重装");
        MarkApplied(index, false);
        return true;
    }
    if (index == IT_PERF_POWER_PLAN) {
        CmdOut s = RunCmd(L"powercfg /setactive 381b4222-f694-41f0-9685-ff5bb260df2e");
        if (s.code == 0) {
            logMsg(LV_OK, L"  电源计划 → 平衡（已恢复）");
            MarkApplied(index, false);
            return true;
        }
        logMsg(LV_WARN, L"  切回平衡电源计划失败");
        return false;
    }
    if (index == IT_PERF_HIBERNATE) {
        CmdOut o = RunCmd(L"powercfg /hibernate on");
        if (o.code == 0) {
            logMsg(LV_OK, L"  休眠已重新开启（已恢复）");
            MarkApplied(index, false);
            return true;
        }
        logMsg(LV_WARN, L"  重新开启休眠失败");
        return false;
    }
    if (IsServiceItem(index)) {
        const wchar_t *svc = (index == IT_PERF_DIAGTRACK) ? L"DiagTrack" : L"dmwappushservice";
        DWORD st = (index == IT_PERF_DIAGTRACK) ? SERVICE_AUTO_START : SERVICE_DEMAND_START;
        ReadBackupDword(index, L"svcstart", &st);
        bool ok = SvcSetStart(svc, st);
        /* 旧版留下的备份可能本身已是「禁用」，此时改回 Windows 默认启动类型 */
        if (ok && st == SERVICE_DISABLED) {
            st = (index == IT_PERF_DIAGTRACK) ? SERVICE_AUTO_START : SERVICE_DEMAND_START;
            ok = SvcSetStart(svc, st);
        }
        bool had = false;
        RestoreRegList(index, &had);
        if (ok) {
            const wchar_t *desc = st == SERVICE_AUTO_START ? L"自动"
                                : st == SERVICE_DEMAND_START ? L"手动"
                                : st == SERVICE_DISABLED ? L"禁用（保持原样）" : L"原值";
            logMsg(LV_OK, Fmt(L"  服务 %s 已恢复为修改前的启动类型（%s）", svc, desc));
            MarkApplied(index, false);
            return true;
        }
        logMsg(LV_FAIL, Fmt(L"  服务 %s 恢复失败（需要管理员权限）", svc));
        return false;
    }
    if (index == IT_SYS_FIREWALL) {
        CmdOut r = RunCmd(L"netsh advfirewall set allprofiles state on");
        if (r.code == 0) {
            logMsg(LV_OK, L"  防火墙 → 开启（域 / 专用 / 公用，已恢复）");
            MarkApplied(index, false);
            return true;
        }
        logMsg(LV_FAIL, L"  重新开启防火墙失败（需要管理员权限）");
        return false;
    }
    if (index == IT_MEM_MIGRATE) {
        bool had = false;
        bool ok = RestoreRegList(index, &had);
        if (ok && had) {
            MarkApplied(index, false);
            if (DetectItemState(index)) {
                logMsg(LV_WARN, L"  原备份记录的位置仍是优化状态，改用 Windows 默认目录恢复");
                return ApplyOffDefaults(index, p);
            }
            logMsg(LV_OK, L"  桌面 / 文档 / 下载 的注册表位置已恢复到修改前（已复制的文件保留，未删除）");
            if (!StepRestartExplorer())
                logMsg(LV_WARN, L"  注册表已恢复，但资源管理器未能重启，重新登录后生效");
            return true;
        }
        if (ok) {
            /* 之前不是本工具改的（没有备份）：写回 Windows 默认目录 */
            bool r = ApplyOffDefaults(index, p);
            MarkApplied(index, false);
            return r;
        }
        logMsg(LV_FAIL, L"  恢复用户文件夹注册表失败");
        return false;
    }

    /* 默认：把备份的注册表值原样写回；没有备份则写回 Windows 默认值 */
    bool had = false;
    bool ok = RestoreRegList(index, &had);
    if (ok && had) {
        MarkApplied(index, false);
        if (DetectItemState(index)) {
            logMsg(LV_WARN, L"  原备份记录的值仍是优化状态（旧版备份或当时已被其它工具优化），改用 Windows 默认值恢复");
            return ApplyOffDefaults(index, p);
        }
        logMsg(LV_OK, L"  已恢复修改前的设置");
        return true;
    }
    if (ok) {
        bool r = ApplyOffDefaults(index, p);
        MarkApplied(index, false);
        return r;
    }
    logMsg(LV_FAIL, L"  恢复修改前的设置失败");
    return false;
}

} /* namespace eng */
