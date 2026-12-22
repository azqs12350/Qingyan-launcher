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
    std::wstring out;
};

static CmdOut RunCmd(const std::wstring &cmd, DWORD timeoutMs = 60000)
{
    CmdOut r;
    r.code = -1;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return r;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    std::wstring full = L"cmd.exe /c " + cmd;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, (LPWSTR)full.c_str(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return r;
    }

    std::string bytes;
    DWORD start = GetTickCount();
    for (;;) {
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
        if (GetTickCount() - start > timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    r.code = (int)code;

    if (!bytes.empty()) {
        int n = MultiByteToWideChar(CP_ACP, 0, bytes.c_str(), (int)bytes.size(), nullptr, 0);
        if (n > 0) {
            std::wstring w((size_t)n, L'\0');
            MultiByteToWideChar(CP_ACP, 0, bytes.c_str(), (int)bytes.size(), &w[0], n);
            r.out = Trim(w);
        }
    }

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return r;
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
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_STOP);
    if (svc) {
        SERVICE_STATUS st{};
        ControlService(svc, SERVICE_CONTROL_STOP, &st);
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

/* ------------------------------------------------------------------- 各步骤 */
static bool StepExplorer()
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const wchar_t *ex =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer";
    bool ok = true;
    ok = ApplyDword(adv, L"LaunchTo", 1) && ok;
    ok = ApplyDword(adv, L"Hidden", 1) && ok;

    DWORD zero = 0;
    if (RegBin(ex, L"link", (const BYTE *)&zero, sizeof(zero)))
        logMsg(LV_OK, L"  link = 0（取消快捷方式后缀）");
    else {
        logMsg(LV_FAIL, L"  link: 写入失败");
        ok = false;
    }
    return ok;
}

static bool StepTaskbar()
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    struct D {
        const wchar_t *name;
        DWORD val;
        bool protect;
    };
    const D list[] = {
        { L"TaskbarAl", 1, false },
        { L"SearchboxTaskbarMode", 0, false },
        { L"TaskbarDa", 0, true },
        { L"TaskbarWidgets", 0, false },
        { L"TaskbarMn", 0, false },
        { L"ShowTaskViewButton", 1, false },
        { L"TaskbarSd", 0, false },
        { L"ShowCopilotButton", 0, false },
        { L"Start_TrackProgs", 0, false },
        { L"Start_ShowRecentDocs", 0, false },
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++)
        if (!ApplyDword(adv, list[i].name, list[i].val, list[i].protect)) ok = false;

    ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Feeds",
               L"ShellFeedsTaskbarViewMode", 2, true);
    ApplyDword(L"HKCU\\Software\\Policies\\Microsoft\\Windows\\WindowsCopilot",
               L"AllowWindowsCopilot", 0);
    return ok;
}

static bool StepPrivacy()
{
    const wchar_t *adv =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const wchar_t *cdm =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
    const wchar_t *search = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Search";
    bool ok = true;

    ok = ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                    L"Enabled", 0) && ok;
    ok = ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo",
                    L"RegisteredByUser", 0) && ok;
    ok = ApplyDword(adv, L"ActivityHistoryEnabled", 0) && ok;
    ok = ApplyDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Diagnostics",
                    L"DiagnosticsLevel", 0) && ok;
    ok = ApplyDword(L"HKCU\\Software\\Microsoft\\Input\\Settings",
                    L"IsExpansionEnabled", 0) && ok;

    const wchar_t *cdmNames[] = {
        L"SubscribedContent-338388Enabled",
        L"SubscribedContent-338389Enabled",
        L"SubscribedContent-310093Enabled",
        L"SubscribedContent-353698Enabled",
        L"SubscribedContent-353694Enabled",
        L"SystemSettingsSuggestionsEnabled",
        L"RotatingLockScreenEnabled",
        L"RotatingLockScreenOverlayEnabled",
        L"SoftLandingEnabled",
        L"SilentInstalledAppsEnabled",
    };
    for (size_t i = 0; i < sizeof(cdmNames) / sizeof(cdmNames[0]); i++)
        ok = ApplyDword(cdm, cdmNames[i], 0) && ok;

    ok = ApplyDword(adv, L"ShowSyncProviderNotifications", 0) && ok;

    /* Win11 新版对搜索项有保护，失败只警告 */
    ok = ApplyDword(search, L"BingSearchEnabled", 0, true) && ok;
    ok = ApplyDword(search, L"AllowSearchToUseCloud", 0, true) && ok;
    ok = ApplyDword(search, L"AllowSearchToUseLocation", 0, true) && ok;
    return ok;
}

static bool StepPerformance()
{
    const wchar_t *kHighPerf = L"8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";

    /* 电源计划：先查当前激活方案 */
    CmdOut act = RunCmd(L"powercfg /getactivescheme");
    std::wstring lower = Lower(act.out);
    if (act.code == 0 && lower.find(kHighPerf) != std::wstring::npos) {
        logMsg(LV_OK, L"  电源计划已是高性能，跳过");
    } else {
        RunCmd(std::wstring(L"powercfg /duplicatescheme ") + kHighPerf);
        CmdOut s = RunCmd(std::wstring(L"powercfg /setactive ") + kHighPerf);
        if (s.code == 0)
            logMsg(LV_OK, L"  电源计划 → 高性能");
        else
            logMsg(LV_WARN, L"  切换高性能失败（可能系统不同）");
    }

    /* 休眠：查 HibernateEnabled，已是 0 就跳过 */
    DWORD hib = 1;
    bool hasHib = RegGetDword(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Power",
                              L"HibernateEnabled", &hib);
    if (hasHib && hib == 0) {
        logMsg(LV_OK, L"  休眠已关闭，跳过");
    } else {
        CmdOut o = RunCmd(L"powercfg /hibernate off");
        if (o.code == 0)
            logMsg(LV_OK, L"  休眠已关闭");
        else
            logMsg(LV_WARN, L"  关闭休眠失败（可能不支持休眠）");
    }

    /* 服务 */
    const wchar_t *svcs[] = {
        L"SysMain", L"DiagTrack", L"dmwappushservice",
        L"XblAuthManager", L"XblGameSave", L"XboxNetApiSvc",
    };
    for (size_t i = 0; i < sizeof(svcs) / sizeof(svcs[0]); i++) {
        DWORD st = 0;
        if (!SvcQueryStart(svcs[i], &st)) {
            logMsg(LV_INFO, Fmt(L"  服务 %s 不存在，跳过", svcs[i]));
            continue;
        }
        if (st == SERVICE_DISABLED) {
            logMsg(LV_OK, Fmt(L"  服务 %s 已是 disabled，跳过", svcs[i]));
            continue;
        }
        SvcStop(svcs[i]);
        if (SvcDisable(svcs[i]))
            logMsg(LV_OK, Fmt(L"  服务 %s → disabled", svcs[i]));
        else
            logMsg(LV_WARN, Fmt(L"  %s: 需要管理员权限才能禁用服务", svcs[i]));
    }

    /* UWP 后台 */
    const wchar_t *bg =
        L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications";
    DWORD cur = 0;
    if (RegGetDword(bg, L"GlobalUserDisabled", &cur) && cur == 1)
        logMsg(LV_OK, L"  UWP 后台限制已开启，跳过");
    else if (RegDword(bg, L"GlobalUserDisabled", 1))
        logMsg(LV_OK, L"  限制 UWP 后台");
    else
        logMsg(LV_WARN, L"  UWP 后台: 写入失败");

    /* 游戏栏 / GameDVR */
    RegDword(L"HKCU\\Software\\Microsoft\\GameBar", L"UseNexusForGameBarEnabled", 0);
    RegDword(L"HKCU\\Software\\Microsoft\\GameBar", L"ShowStartupPanel", 0);
    RegDword(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", 0);
    RegDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
             L"AppCaptureEnabled", 0);

    /* OneDrive 自启 */
    std::wstring od;
    if (RegGetStr(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                  L"OneDrive", &od) && !od.empty()) {
        RegSz(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"OneDrive", L"");
        RunCmd(L"taskkill /f /im OneDrive.exe", 20000);
        logMsg(LV_OK, L"  OneDrive 自启已禁用");
    } else {
        logMsg(LV_OK, L"  OneDrive 自启已禁用，跳过");
    }

    /* 窗口动画 */
    std::wstring anim;
    if (!RegGetStr(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", &anim)
        || anim != L"1")
        RegSz(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", L"1");
    std::wstring delay;
    if (!RegGetStr(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay", &delay)
        || delay != L"400")
        RegSz(L"HKCU\\Control Panel\\Desktop", L"MenuShowDelay", L"400");

    return true;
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
    std::wstring low = Lower(cur.out);
    if (cur.code == 0 && low.find(L"off") != std::wstring::npos &&
        low.find(L"on") == std::wstring::npos) {
        logMsg(LV_OK, L"  防火墙已是关闭状态，跳过");
        return true;
    }
    CmdOut r = RunCmd(L"netsh advfirewall set allprofiles state off");
    if (r.code == 0) {
        logMsg(LV_OK, L"  防火墙 → 关闭");
        return true;
    }
    logMsg(LV_FAIL, L"  防火墙: 关闭失败（需要管理员权限）");
    return false;
}

static bool StepPagefile(const Params &p)
{
    const wchar_t *mm =
        L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    if (!RegDword(mm, L"AutomaticManagedPagefile", 0)) {
        logMsg(LV_FAIL, L"  关闭自动管理页面文件失败（需管理员）");
        return false;
    }
    logMsg(LV_OK, L"  自动管理页面文件 → 关闭");

    std::vector<std::wstring> list;
    RegGetMulti(mm, L"PagingFiles", &list);

    wchar_t letter = p.drive.empty() ? L'D' : (wchar_t)towupper(p.drive[0]);
    if (!((letter >= L'A' && letter <= L'Z'))) letter = L'D';

    std::vector<std::wstring> kept;
    for (size_t i = 0; i < list.size(); i++) {
        if (!list[i].empty() && (wchar_t)towupper(list[i][0]) == letter) continue;
        kept.push_back(list[i]);
    }
    kept.push_back(Fmt(L"%c:\\pagefile.sys %d %d", letter, p.initMb, p.maxMb));

    if (!RegSetMulti(mm, L"PagingFiles", kept)) {
        logMsg(LV_FAIL, L"  写入 PagingFiles 失败（需管理员）");
        return false;
    }
    logMsg(LV_OK, Fmt(L"  页面文件 → %c:\\pagefile.sys (%d-%dMB)", letter,
                      p.initMb, p.maxMb));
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
        logMsg(LV_OK, L"  Defender 策略已写入（防篡改开启时需手动关闭或重启进安全中心）");
    else
        logMsg(LV_WARN, L"  部分项写入失败（需管理员 / 防篡改开启）");
    return ok;
}

/* ------------------------------------------------------------ 预装推广清单 */
const BloatItem BLOAT[] = {
    { L"Microsoft Teams", L"Teams$|Teams\\.", L"MicrosoftTeams" },
    { L"Xbox 应用", L"XboxApp|Xbox\\.App", L"Microsoft.XboxApp" },
    { L"Xbox 游戏吧", L"XboxGaming|XboxIdentity", L"Microsoft.XboxGamingOverlay" },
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

    /* Appx 清理：写临时 ps1 再执行，避免命令行引号地狱 */
    {
        std::wstring script;
        script += L"$patterns = @(" + patterns + L")\r\n";
        script += L"$pkgNames = Get-AppxPackage -AllUsers | Select-Object -ExpandProperty Name -Unique\r\n";
        script += L"$targets = $pkgNames | Where-Object { $pn = $_; $patterns | ForEach-Object "
                  L"{ if ($pn -match $_) { $pn } } } | Select-Object -Unique\r\n";
        script += L"if ($targets) {\r\n";
        script += L"  $targets | ForEach-Object { Write-Host \"Appx: $_\"; "
                  L"Get-AppxPackage $_ -AllUsers | Remove-AppxPackage -ErrorAction SilentlyContinue }\r\n";
        script += L"} else { Write-Host 'Appx: no match' }\r\n";
        script += L"Write-Host 'OK'\r\n";

        wchar_t tmpDir[MAX_PATH];
        GetTempPathW(MAX_PATH, tmpDir);
        wchar_t tmpFile[MAX_PATH];
        /* 用系统生成的不重复文件名，别用固定名：固定名等于给提权留了可预测的落点 */
        if (!GetTempFileNameW(tmpDir, L"qyo", 0, tmpFile)) {
            logMsg(LV_WARN, L"  无法创建临时脚本，跳过 Appx 清理");
            tmpFile[0] = 0;
        }
        if (tmpFile[0]) {
            HANDLE h = CreateFileW(tmpFile, GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                logMsg(LV_WARN, L"  临时脚本无法写入，跳过 Appx 清理");
            } else {
                /* 纯 ASCII 脚本：直接按 UTF-8（与 ASCII 等价）写入，无 BOM */
                std::string utf8;
                int need = WideCharToMultiByte(CP_UTF8, 0, script.c_str(),
                                               (int)script.size(), nullptr, 0, nullptr, nullptr);
                if (need > 0) {
                    utf8.resize((size_t)need);
                    WideCharToMultiByte(CP_UTF8, 0, script.c_str(), (int)script.size(),
                                        &utf8[0], need, nullptr, nullptr);
                    DWORD written = 0;
                    WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
                }
                CloseHandle(h);

                std::wstring ps = L"%SystemRoot%\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
                CmdOut r = RunCmd(L"\"" + ps + L"\" -NoProfile -ExecutionPolicy Bypass -File \""
                                  + std::wstring(tmpFile) + L"\"", 180000);
                /* 逐行汇报匹配到的包 */
                size_t pos = 0;
                while (pos <= r.out.size()) {
                    size_t nl = r.out.find(L'\n', pos);
                    std::wstring line = Trim(r.out.substr(pos, nl == std::wstring::npos
                                                                  ? std::wstring::npos
                                                                  : nl - pos));
                    if (!line.empty() && line != L"OK" &&
                        line.compare(0, 7, L"Appx: no") != 0)
                        logMsg(LV_OK, L"  " + line);
                    if (nl == std::wstring::npos) break;
                    pos = nl + 1;
                }
                if (r.code == 0 && r.out.find(L"OK") != std::wstring::npos)
                    logMsg(LV_OK, L"  Appx 清理完成");
                else
                    logMsg(LV_WARN, L"  Appx 部分失败（需管理员 / 应用被占用）");
                DeleteFileW(tmpFile);
            }
        }
    }

    /* winget 逐个试 */
    for (size_t i = 0; i < wingets.size(); i++) {
        CmdOut r = RunCmd(L"winget uninstall --id " + wingets[i] + L" -e --silent", 90000);
        if (r.code == 0)
            logMsg(LV_OK, L"  winget 卸载 " + wingets[i]);
        else if (Lower(r.out).find(L"not found") != std::wstring::npos ||
                 Lower(r.out).find(L"没有找到") != std::wstring::npos)
            logMsg(LV_INFO, L"  winget " + wingets[i] + L": 未安装，跳过");
        else
            logMsg(LV_WARN, Fmt(L"  winget %s: exit %d", wingets[i].c_str(), r.code));
    }
    return true;
}

static bool StepRestartExplorer()
{
    RunCmd(L"taskkill /f /im explorer.exe", 20000);
    Sleep(1200);
    ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
    logMsg(LV_OK, L"  资源管理器已重启");
    return true;
}

static bool StepMigrate(const Params &p)
{
    std::wstring root = p.migrateTarget.empty() ? std::wstring(L"D:\\用户文件夹")
                                                : p.migrateTarget;
    CreateDirectoryW(root.c_str(), nullptr);

    wchar_t prof[MAX_PATH] = { 0 };
    GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
    std::wstring profile = prof;
    if (profile.empty()) {
        logMsg(LV_FAIL, L"  读不到 USERPROFILE，无法迁移");
        return false;
    }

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
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        std::wstring src = profile + L"\\" + pairs[i].sub;
        std::wstring dst = root + L"\\" + pairs[i].sub;
        CreateDirectoryW(dst.c_str(), nullptr);
        logMsg(LV_INFO, L"  复制 " + std::wstring(pairs[i].sub) + L": " + src + L" → " + dst);
        CmdOut r = RunCmd(Fmt(L"robocopy \"%s\" \"%s\" /E /XO /R:1 /W:1 /NFL /NDL /NJH /NJS /NP",
                              src.c_str(), dst.c_str()), 180000);
        if (r.code >= 0 && r.code <= 7)
            logMsg(LV_OK, L"  " + std::wstring(pairs[i].sub) + L" 复制完成");
        else {
            logMsg(LV_FAIL, Fmt(L"  %s robocopy 异常退出码 %d", pairs[i].sub, r.code));
            ok = false;
        }
        if (!RegSz(usf, pairs[i].regName, dst, REG_EXPAND_SZ)) {
            logMsg(LV_FAIL, Fmt(L"  注册表 %s 写入失败", pairs[i].regName));
            ok = false;
        } else {
            logMsg(LV_OK, Fmt(L"  注册表 %s = %s", pairs[i].regName, dst.c_str()));
        }
    }

    StepRestartExplorer();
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

static bool StepTaskbarCombined()
{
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

/* --------------------------------------------------------------- 模块定义 */
const ModuleDef MODULES[] = {
    { L"文件资源管理器", L"Win+E 打开此电脑 / 显示隐藏文件 / 取消快捷方式后缀", false, false, true },
    { L"任务栏与开始菜单", L"隐藏搜索 / 关闭小组件/Teams/Copilot/推荐", false, false, true },
    { L"始终合并任务栏", L"任务栏按钮始终合并，节省任务栏空间", false, false, true },
    { L"隐私与广告", L"关闭广告 ID / 活动历史 / 诊断 / Bing 搜索 / OneDrive 广告", false, false, true },
    { L"性能与服务", L"高性能电源计划 / 关休眠 / 关 SysMain/DiagTrack/Xbox / 关 GameBar", true, false, true },
    { L"关闭更新自动重启", L"Windows Update 有登录用户时不自动重启", true, false, true },
    { L"防火墙", L"（高风险）一键关闭 Windows 防火墙", true, false, true },
    { L"虚拟内存到 D 盘", L"页面文件移到指定盘（默认 D，4096-8192MB）", true, false, true },
    { L"关闭 Defender", L"（高风险）写入策略关闭 Defender 实时防护", true, false, false },
    { L"卸载预装推广应用", L"清理 Appx 推广包 + winget 卸载，点右侧「配置」可自选", false, true, false },
    { L"重启资源管理器", L"结束并重新启动 explorer.exe，使注册表改动立即生效", false, false, true },
    { L"迁移桌面/文档/下载", L"复制并改注册表到指定根目录（默认 D:\\用户文件夹）", false, false, false },
    { L"隐藏扩展名", L"隐藏已知文件类型的扩展名，Windows 默认行为", false, false, true },
};
static_assert(sizeof(MODULES) / sizeof(MODULES[0]) == MODULE_COUNT, "MODULES 条目数与 engine.h 不一致");

bool RunModule(int index, const Params &p)
{
    switch (index) {
    case MOD_EXPLORER:          return StepExplorer();
    case MOD_TASKBAR:           return StepTaskbar();
    case MOD_TASKBAR_COMBINED:  return StepTaskbarCombined();
    case MOD_PRIVACY:           return StepPrivacy();
    case MOD_PERFORMANCE:       return StepPerformance();
    case MOD_NO_REBOOT:         return StepNoReboot();
    case MOD_FIREWALL:          return StepFirewall();
    case MOD_PAGEFILE:          return StepPagefile(p);
    case MOD_DEFENDER:          return StepDefender();
    case MOD_UNINSTALL:         return StepUninstall(p);
    case MOD_RESTART_EXPLORER:  return StepRestartExplorer();
    case MOD_MIGRATE:           return StepMigrate(p);
    case MOD_HIDE_EXT:          return StepHideExtensions();
    default:
        logMsg(LV_FAIL, Fmt(L"未知模块: %d", index));
        return false;
    }
}

} /* namespace eng */
