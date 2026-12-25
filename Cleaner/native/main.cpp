/* ============================================================================
 *  main.cpp —— 状态、工具函数、窗口过程、交互
 * ==========================================================================*/
#include "app.h"
#include <dwmapi.h>
#include <cmath>
#include <climits>


/* ------------------------------------------------------------------ 状态 */
int  g_mode = MODE_SIMPLE;
bool g_admin = false;
bool g_scanDone = false, g_selectionInit = false;
bool g_sel[16] = { false };
std::wstring g_scannedAt;
bool g_scanning = false, g_cleaning = false;
int  g_scanPct = 0, g_cleanPct = 0;
std::wstring g_scanText, g_cleanText;
std::vector<CleanCategory> g_cats;
CleanResult g_result;
bool g_hasResult = false;
int  g_resultMode = MODE_SIMPLE;

std::vector<DirRoot> g_roots;
std::wstring g_tgtBase, g_tgtMapFile, g_tgtScannedAt, g_activeScope = L"home", g_query;
bool g_tgtScanDone = false, g_tgtScanning = false, g_tgtTrashing = false, g_sortSize = true;
int  g_tgtPct = 0;
std::wstring g_tgtText;
std::vector<std::wstring> g_selNames[4];
TrashResult g_trashResult;
bool g_hasTrashResult = false;

std::wstring g_statusText = L"就绪";
int  g_statusTone = 0;

bool g_modal = false;
int  g_modalKind = 0;
int  g_dlgT = 0;
std::vector<std::pair<std::wstring, std::wstring> > g_modalRows;
std::wstring g_modalTitle, g_modalSubtitle, g_modalTotalLabel, g_modalTotal, g_modalNote, g_modalConfirmText;

bool g_searchFocus = false;
std::wstring g_searchBuffer;

int g_scroll = 0, g_scrollTarget = 0, g_contentH = 0, g_viewH = 0;
int g_tScroll = 0, g_tScrollTarget = 0, g_tListH = 0, g_tContentH = 0;
int g_navAnimFrom = 0, g_navT = 1000, g_pageT = 1000;
int g_rippleId = 0, g_rippleX = 0, g_rippleY = 0, g_rippleMaxR = 0, g_rippleT = 1000;
int g_animId = 0, g_animFrom = 0, g_animT = 1000;

std::vector<std::wstring> g_rowNames, g_rowScopes;
int g_rowLimit = 180;

static HWND        g_hwndMain = NULL;
static std::vector<int> g_modalIds;
static std::wstring g_iniPath;
/* 窗口几何：读设置时填，关闭时写回 */
static int g_winX = INT_MIN, g_winY = INT_MIN, g_winW = 0, g_winH = 0;
static int g_winMax = 0;
static bool g_closePending = false;    /* 点了关闭但后台任务还在收尾，等它退出再销毁窗口 */

static void SaveSettings(void);

static bool AnyBusy(void)
{
    return g_scanning || g_cleaning || g_tgtScanning || g_tgtTrashing;
}

/* 后台线程发完完成消息后立即返回：这里等它真正退出再关句柄。
   配合 SpawnWorker 的“已有任务就拒绝启动”，保证任何时刻只有一个后台任务，
   句柄和取消标志不会被新任务覆盖。 */
static void WorkerJoin(void)
{
    HANDLE h = (HANDLE)InterlockedExchangePointer((PVOID *)&g_workerThread, NULL);
    if (h) {
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }
}

static void FinalizeClose(HWND hwnd)
{
    SaveSettings();
    ReleaseResources();
    DestroyWindow(hwnd);
}

/* ---------------------------------------------------------------- 工具函数 */
std::wstring FmtBytes(i64 bytes)
{
    wchar_t buf[64];
    if (bytes < 0) return L"—";
    if (bytes < 1024) {
        swprintf(buf, 64, L"%lld B", bytes);
        return buf;
    }
    if (bytes < 1024 * 1024) {
        double kb = (double)bytes / 1024.0;
        if (kb < 10.0) swprintf(buf, 64, L"%.1f KB", kb);
        else swprintf(buf, 64, L"%.0f KB", kb);
        return buf;
    }
    if (bytes < (i64)1024 * 1024 * 1024) {
        double mb = (double)bytes / (1024.0 * 1024.0);
        if (mb < 10.0) swprintf(buf, 64, L"%.1f MB", mb);
        else swprintf(buf, 64, L"%.0f MB", mb);
        return buf;
    }
    {
        double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb < 10.0) swprintf(buf, 64, L"%.2f GB", gb);
        else swprintf(buf, 64, L"%.1f GB", gb);
        return buf;
    }
}

std::wstring FmtNum(i64 value)
{
    std::wstring s = std::to_wstring(value < 0 ? -value : value);
    std::wstring out;
    int count = 0;
    for (int i = (int)s.size() - 1; i >= 0; i--) {
        out.push_back(s[i]);
        if (++count % 3 == 0 && i > 0) out.push_back(L',');
    }
    std::wstring rev(out.rbegin(), out.rend());
    if (value < 0) rev = L"-" + rev;
    return rev;
}

std::wstring NowClock(void)
{
    SYSTEMTIME st;
    wchar_t buf[64];
    GetLocalTime(&st);
    swprintf(buf, 64, L"%02d:%02d", st.wHour, st.wMinute);
    return buf;
}

std::wstring CurrentTimeTag(void)
{
    SYSTEMTIME st;
    wchar_t buf[64];
    GetLocalTime(&st);
    swprintf(buf, 64, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

std::wstring FmtClock(const std::wstring &tag) { return tag; }

void SetStatus(const std::wstring &text, int tone)
{
    g_statusText = text;
    g_statusTone = tone;
    if (g_hwndMain) InvalidateRect(g_hwndMain, NULL, FALSE);
}

static std::wstring LowerCopy(const std::wstring &s)
{
    std::wstring r = s;
    for (size_t i = 0; i < r.size(); i++)
        if (r[i] >= L'A' && r[i] <= L'Z') r[i] = (wchar_t)(r[i] - L'A' + L'a');
    return r;
}

/* -------------------------------------------------------------- 选择与列表 */
int ScopeIndex(const std::wstring &scope)
{
    if (scope == L"home") return 0;
    if (scope == L"appdata-local") return 1;
    if (scope == L"appdata-locallow") return 2;
    if (scope == L"appdata-roaming") return 3;
    return 0;
}

std::vector<std::wstring> *ScopeSelection(const std::wstring &scope)
{
    return &g_selNames[ScopeIndex(scope)];
}

DirRoot *ActiveRoot(void)
{
    if (g_roots.empty()) return NULL;
    for (size_t i = 0; i < g_roots.size(); i++)
        if (g_roots[i].scope == g_activeScope) return &g_roots[i];
    return &g_roots[0];
}

BOOL CategoryIsSelectable(int i)
{
    if (i < 0 || i >= (int)g_cats.size()) return FALSE;
    if (!g_scanDone) return FALSE;
    return (g_cats[i].available && g_cats[i].size > 0) ? TRUE : FALSE;
}

i64 SelectedCategorySize(void)
{
    i64 total = 0;
    for (int i = 0; i < (int)g_cats.size(); i++)
        if (g_sel[i] && CategoryIsSelectable(i)) total += g_cats[i].size;
    return total;
}

std::vector<DirEntry *> VisibleEntries(void)
{
    std::vector<DirEntry *> out;
    DirRoot *root = ActiveRoot();
    std::wstring q = LowerCopy(g_query);
    if (!root) return out;

    for (size_t i = 0; i < root->entries.size(); i++) {
        DirEntry *e = &root->entries[i];
        if (!q.empty()) {
            std::wstring hay = LowerCopy(e->name + L" " + e->displayName + L" " + e->description +
                                         L" " + e->category + L" " + e->reason + L" " + e->type);
            if (hay.find(q) == std::wstring::npos) continue;
        }
        out.push_back(e);
    }
    if (g_sortSize) {
        std::sort(out.begin(), out.end(), [](DirEntry *a, DirEntry *b) {
            if (a->size != b->size) return a->size > b->size;
            return a->name < b->name;
        });
    } else {
        std::sort(out.begin(), out.end(), [](DirEntry *a, DirEntry *b) {
            return a->name < b->name;
        });
    }
    return out;
}

/* ----------------------------------------------------------------- 弹窗 */
static void CloseModal(void)
{
    g_modal = false;
    g_modalIds.clear();
    g_modalRows.clear();
    g_searchFocus = false;
    InvalidateRect(g_hwndMain, NULL, FALSE);
}

static void OpenCleanModal(const std::vector<int> &ids)
{
    i64 total = 0;
    g_modalIds = ids;
    g_modalRows.clear();
    for (size_t i = 0; i < ids.size(); i++) {
        int idx = ids[i];
        if (idx < 0 || idx >= (int)g_cats.size()) continue;
        total += g_cats[idx].size;
        g_modalRows.push_back(std::make_pair(g_cats[idx].name, FmtBytes(g_cats[idx].size)));
    }
    g_modalKind = 0;
    g_modalTitle = L"确认清理这些内容？";
    g_modalSubtitle = L"以下项目会被永久删除；其中缓存类内容在使用过程中会自动重建。";
    g_modalTotalLabel = L"预计释放";
    g_modalTotal = FmtBytes(total);
    g_modalNote = L"只删除临时文件与缓存，不会改动文档、图片等个人文件；被其他程序占用的文件会自动跳过。";
    g_modalConfirmText = L"开始清理";
    g_modal = true;
    g_modalRows.shrink_to_fit();
    InvalidateRect(g_hwndMain, NULL, FALSE);
}

static void OpenTrashModal(const std::wstring &scope, const std::vector<std::wstring> &names)
{
    i64 total = 0;
    g_modalIds.clear();
    g_modalRows.clear();
    g_modalKind = 1;
    {
        DirRoot *root = ActiveRoot();
        if (root) {
            for (size_t i = 0; i < names.size(); i++) {
                for (size_t k = 0; k < root->entries.size(); k++) {
                    if (root->entries[k].name == names[i]) {
                        total += root->entries[k].size;
                        g_modalRows.push_back(std::make_pair(
                            root->entries[k].displayName.empty() ? root->entries[k].name
                                                                 : root->entries[k].displayName,
                            FmtBytes(root->entries[k].size)));
                        break;
                    }
                }
            }
        }
    }
    g_modalTitle = L"确认移入回收站？";
    g_modalSubtitle = L"这些目录会连同内部全部内容一起移入回收站，之后仍可从回收站还原。";
    g_modalTotalLabel = L"合计大小";
    g_modalTotal = FmtBytes(total);
    g_modalNote = L"受保护的个人文件夹、OneDrive 与不建议清理的目录不在可选范围内。";
    g_modalConfirmText = L"移入回收站";
    g_modal = true;
    g_activeScope = scope;
    InvalidateRect(g_hwndMain, NULL, FALSE);
}

/* --------------------------------------------------------------- 点击处理 */
static void SelectAllCategories(void)
{
    for (int i = 0; i < (int)g_cats.size(); i++)
        if (CategoryIsSelectable(i)) g_sel[i] = true;
}

static void DoClick(HWND hwnd, int id)
{
    if (id == ID_NONE) return;
    if (g_closePending) return;     /* 正在安全收尾关闭，忽略一切交互 */

    if (g_modal) {
        if (id == ID_M_CANCEL) { CloseModal(); return; }
        if (id == ID_M_CONFIRM) {
            int kind = g_modalKind;
            std::vector<int> ids = g_modalIds;
            std::wstring scope = g_activeScope;
            std::vector<std::wstring> names;
            if (kind == 1) names = *ScopeSelection(scope);
            CloseModal();
            if (kind == 0) {
                if (ids.empty()) return;
                g_cleaning = true;
                g_cleanPct = 0;
                g_cleanText = L"准备清理…";
                g_hasResult = false;
                g_resultMode = g_mode;
                SetStatus(L"正在清理…", 1);
                if (!StartClean(hwnd, ids)) {
                    g_cleaning = false;
                    SetStatus(L"已有后台任务在运行，请稍候再试", 2);
                }
            } else {
                if (names.empty()) return;
                g_tgtTrashing = true;
                g_tgtPct = 0;
                g_tgtText = L"准备移动…";
                g_hasTrashResult = false;
                SetStatus(L"正在移入回收站…", 1);
                if (!StartTrash(hwnd, scope, names)) {
                    g_tgtTrashing = false;
                    SetStatus(L"已有后台任务在运行，请稍候再试", 2);
                }
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return;
        }
        /* 弹窗打开期间，其它按钮 id（键盘回车带出的旧 hover/focus 或残留点击）一律吞掉，不许穿透到底下页面 */
        return;
    }

    if (id >= ID_DOT0 && id < ID_DOT0 + PaletteCount()) {
        if (g_palIdx != (id - ID_DOT0)) {
            g_palIdx = id - ID_DOT0;
            BeginThemeTransition(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return;
    }

    switch (id) {
    case ID_MIN: ShowWindow(hwnd, SW_MINIMIZE); return;
    case ID_MAX:
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        else ShowWindow(hwnd, SW_MAXIMIZE);
        return;
    case ID_CLOSE: PostMessageW(hwnd, WM_CLOSE, 0, 0); return;

    case ID_NAV1:
    case ID_NAV2:
    case ID_NAV3:
        {
            int mode = id - ID_NAV1;
            if (mode != g_mode) {
                g_mode = mode;
                g_pageT = 0;
                g_scroll = 0;
                g_scrollTarget = 0;
                g_searchFocus = false;
                SetTimer(hwnd, 11, 16, NULL);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return;

    case ID_ELEVATE:
        if (!g_admin) ElevateToAdmin(hwnd);
        return;

    case ID_EXCLUDE:
        ExcludeEnsureFile();
        {
            std::wstring f = ExcludeFile();
            if (!f.empty()) OpenPath(f);
        }
        SetStatus(L"编辑 exclude.txt 后回到这里，命中名单的目录会自动置灰跳过", 0);
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_S_PRIMARY:
        if (AnyBusy()) { SetStatus(L"当前有后台任务在运行，请等它完成后再试", 2); return; }
        if (!g_scanDone) {
            g_scanning = true;
            g_scanPct = 0;
            g_scanText = L"准备扫描…";
            g_hasResult = false;
            g_pageT = 1000;
            SetStatus(L"正在扫描…", 1);
            if (!StartScan(hwnd)) {
                g_scanning = false;
                SetStatus(L"已有后台任务在运行，请稍候再试", 2);
            }
        } else {
            std::vector<int> ids;
            for (int i = 0; i < (int)g_cats.size(); i++) {
                const CleanCategory &c = g_cats[i];
                if (c.safe && c.available && c.size > 0 && c.risk != RISK_HIGH) ids.push_back(i);
            }
            if (ids.empty()) return;
            OpenCleanModal(ids);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_S_RESCAN:
        if (AnyBusy()) { SetStatus(L"当前有后台任务在运行，请等它完成后再试", 2); return; }
        InvalidateMeasureCache();       /* 手动重扫不走缓存，数字以磁盘当前状态为准 */
        g_scanning = true;
        g_scanPct = 0;
        g_scanText = L"准备扫描…";
        g_hasResult = false;
        SetStatus(L"正在扫描…", 1);
        if (!StartScan(hwnd)) {
            g_scanning = false;
            SetStatus(L"已有后台任务在运行，请稍候再试", 2);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_A_RESCAN:
        if (AnyBusy()) { SetStatus(L"当前有后台任务在运行，请等它完成后再试", 2); return; }
        InvalidateMeasureCache();
        g_scanning = true;
        g_scanPct = 0;
        g_scanText = L"准备扫描…";
        g_hasResult = false;
        SetStatus(L"正在扫描…", 1);
        if (!StartScan(hwnd)) {
            g_scanning = false;
            SetStatus(L"已有后台任务在运行，请稍候再试", 2);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_A_SELECTALL:
        if (g_scanning) return;
        SelectAllCategories();
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_A_CLEAN:
        {
            std::vector<int> ids;
            for (int i = 0; i < (int)g_cats.size(); i++)
                if (g_sel[i] && CategoryIsSelectable(i) && g_cats[i].size > 0) ids.push_back(i);
            if (ids.empty()) return;
            OpenCleanModal(ids);
        }
        return;

    case ID_T_SORT:
        g_sortSize = !g_sortSize;
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_T_OPENBASE:
        {
            DirRoot *root = ActiveRoot();
            if (root) OpenPath(root->dir);
        }
        return;

    case ID_T_SCAN:
        if (AnyBusy()) { SetStatus(L"当前有后台任务在运行，请等它完成后再试", 2); return; }
        InvalidateMeasureCache();
        g_tgtScanning = true;
        g_tgtPct = 0;
        g_tgtText = L"准备读取目录…";
        g_hasTrashResult = false;
        SetStatus(L"正在读取目录…", 1);
        if (!StartTargetScan(hwnd)) {
            g_tgtScanning = false;
            SetStatus(L"已有后台任务在运行，请稍候再试", 2);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_T_SELECTALL:
        {
            std::vector<DirEntry *> rows = VisibleEntries();
            std::vector<std::wstring> *sel = ScopeSelection(g_activeScope);
            /* 只全选界面上真正画了复选框的行（前 g_rowLimit 行），避免“看不见的勾选” */
            for (size_t i = 0; i < rows.size() && (int)i < g_rowLimit; i++) {
                if (rows[i]->blocked) continue;
                BOOL exists = FALSE;
                for (size_t k = 0; k < sel->size(); k++)
                    if ((*sel)[k] == rows[i]->name) { exists = TRUE; break; }
                if (!exists) sel->push_back(rows[i]->name);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return;

    case ID_T_CLEAR:
        ScopeSelection(g_activeScope)->clear();
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_T_TRASH:
        {
            std::vector<std::wstring> *sel = ScopeSelection(g_activeScope);
            if (!sel->empty()) OpenTrashModal(g_activeScope, *sel);
        }
        return;

    case ID_T_SEARCH:
        g_searchFocus = true;
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    case ID_T_SEARCHCLR:
        g_query.clear();
        g_searchBuffer.clear();
        g_searchFocus = true;
        InvalidateRect(hwnd, NULL, FALSE);
        return;

    default:
        break;
    }

    /* 指定清除标签页 80~83 */
    if (id >= ID_T_TAB0 && id < ID_T_TAB0 + 4) {
        int idx = id - ID_T_TAB0;
        if (idx < (int)g_roots.size()) {
            g_activeScope = g_roots[idx].scope;
        } else {
            static const wchar_t *scopes[4] = { L"home", L"appdata-local", L"appdata-locallow", L"appdata-roaming" };
            g_activeScope = scopes[idx];
        }
        g_scroll = 0;
        g_scrollTarget = 0;
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    /* 分类卡片 60~69 / 打开目录 70~79 */
    if (id >= ID_A_CAT0 && id < ID_A_CAT0 + 16) {
        int idx = id - ID_A_CAT0;
        if (idx < (int)g_cats.size() && CategoryIsSelectable(idx)) {
            g_sel[idx] = !g_sel[idx];
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return;
    }
    if (id >= ID_A_OPEN0 && id < ID_A_OPEN0 + 16) {
        int idx = id - ID_A_OPEN0;
        if (idx < (int)g_cats.size() && !g_cats[idx].targets.empty()) {
            if (g_cats[idx].id == L"recycle-bin") {
                OpenRecycleBin();
            } else {
                std::wstring p = g_cats[idx].targets[0].path;
                if (g_cats[idx].targets[0].kind == TK_FILE) {
                    /* 单文件目标（如 MEMORY.DMP）：打开所在目录，别把几 GB 的转储文件直接交给调试器 */
                    size_t s = p.find_last_of(L'\\');
                    if (s != std::wstring::npos && s > 2) p = p.substr(0, s);
                }
                OpenPath(p);
            }
        }
        return;
    }

    /* 列表勾选 200~ / 打开 400~ */
    if (id >= ID_T_ROW_CHECK && id < ID_T_ROW_CHECK + 200) {
        int idx = id - ID_T_ROW_CHECK;
        if (idx < (int)g_rowNames.size()) {
            std::vector<DirEntry *> rows = VisibleEntries();
            BOOL blocked = FALSE;
            for (size_t k = 0; k < rows.size(); k++)
                if (rows[k]->name == g_rowNames[idx]) { blocked = rows[k]->blocked; break; }
            if (blocked) return;
            {
                std::vector<std::wstring> *sel = ScopeSelection(g_rowScopes[idx]);
                BOOL found = FALSE;
                for (size_t k = 0; k < sel->size(); k++)
                    if ((*sel)[k] == g_rowNames[idx]) { sel->erase(sel->begin() + k); found = TRUE; break; }
                if (!found) sel->push_back(g_rowNames[idx]);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return;
    }
    if (id >= ID_T_ROW_OPEN && id < ID_T_ROW_OPEN + 200) {
        int idx = id - ID_T_ROW_OPEN;
        if (idx < (int)g_rowNames.size()) {
            DirRoot *root = ActiveRoot();
            if (root) OpenPath(root->dir + L"\\" + g_rowNames[idx]);
        }
        return;
    }
}

/* --------------------------------------------------------------- 输入文字 */
static void AppendSearchChar(wchar_t ch)
{
    if (!g_searchFocus) return;
    if (ch < 32) return;
    if (g_query.size() >= 60) return;
    g_query.push_back(ch);
    g_searchBuffer = g_query;
    InvalidateRect(g_hwndMain, NULL, FALSE);
}

/* --------------------------------------------------------------- 设置读写 */
static void LoadSettings(void)
{
    wchar_t buf[MAX_PATH * 2] = {0};
    wchar_t tmp[64];
    DWORD n;
    DWORD envLen = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);

    /* 环境变量缺失时 buf 是未初始化的，别拿它拼路径 */
    if (envLen == 0 || envLen >= MAX_PATH * 2) return;
    g_iniPath = std::wstring(buf) + L"\\CleanerNative";
    CreateDirectoryW(g_iniPath.c_str(), NULL);
    g_iniPath += L"\\settings.ini";

    n = GetPrivateProfileStringW(L"ui", L"theme", L"0", tmp, 64, g_iniPath.c_str());
    g_palIdx = (int)wcstol(tmp, NULL, 10);
    if (g_palIdx < 0 || g_palIdx >= PaletteCount()) g_palIdx = 0;

    n = GetPrivateProfileStringW(L"ui", L"mode", L"0", tmp, 64, g_iniPath.c_str());
    g_mode = (int)wcstol(tmp, NULL, 10);
    if (g_mode < 0 || g_mode > 2) g_mode = 0;

    n = GetPrivateProfileStringW(L"ui", L"sort", L"1", tmp, 64, g_iniPath.c_str());
    g_sortSize = wcstol(tmp, NULL, 10) ? true : false;
    (void)n;

    /* 窗口位置 / 尺寸 / 最大化状态 */
    n = GetPrivateProfileStringW(L"ui", L"winx", L"", tmp, 64, g_iniPath.c_str());
    if (tmp[0]) g_winX = (int)wcstol(tmp, NULL, 10);
    n = GetPrivateProfileStringW(L"ui", L"winy", L"", tmp, 64, g_iniPath.c_str());
    if (tmp[0]) g_winY = (int)wcstol(tmp, NULL, 10);
    n = GetPrivateProfileStringW(L"ui", L"winw", L"", tmp, 64, g_iniPath.c_str());
    if (tmp[0]) g_winW = (int)wcstol(tmp, NULL, 10);
    n = GetPrivateProfileStringW(L"ui", L"winh", L"", tmp, 64, g_iniPath.c_str());
    if (tmp[0]) g_winH = (int)wcstol(tmp, NULL, 10);
    n = GetPrivateProfileStringW(L"ui", L"winmax", L"0", tmp, 64, g_iniPath.c_str());
    g_winMax = wcstol(tmp, NULL, 10) ? 1 : 0;
    (void)n;

    if (g_tgtBase.empty()) g_tgtBase = HomeDir();
}

static void SaveSettings(void)
{
    wchar_t tmp[64];
    RECT rc;
    WINDOWPLACEMENT wp;
    if (g_iniPath.empty()) return;
    swprintf(tmp, 64, L"%d", g_palIdx);
    WritePrivateProfileStringW(L"ui", L"theme", tmp, g_iniPath.c_str());
    swprintf(tmp, 64, L"%d", g_mode);
    WritePrivateProfileStringW(L"ui", L"mode", tmp, g_iniPath.c_str());
    swprintf(tmp, 64, L"%d", g_sortSize ? 1 : 0);
    WritePrivateProfileStringW(L"ui", L"sort", tmp, g_iniPath.c_str());

    /* 记录窗口几何：最大化时留普通状态的位置，下次还原用 */
    if (g_hwndMain) {
        ZeroMemory(&wp, sizeof(wp));
        wp.length = sizeof(wp);
        GetWindowPlacement(g_hwndMain, &wp);
        rc = wp.rcNormalPosition;
        swprintf(tmp, 64, L"%d", (int)rc.left);
        WritePrivateProfileStringW(L"ui", L"winx", tmp, g_iniPath.c_str());
        swprintf(tmp, 64, L"%d", (int)rc.top);
        WritePrivateProfileStringW(L"ui", L"winy", tmp, g_iniPath.c_str());
        swprintf(tmp, 64, L"%d", (int)(rc.right - rc.left));
        WritePrivateProfileStringW(L"ui", L"winw", tmp, g_iniPath.c_str());
        swprintf(tmp, 64, L"%d", (int)(rc.bottom - rc.top));
        WritePrivateProfileStringW(L"ui", L"winh", tmp, g_iniPath.c_str());
        swprintf(tmp, 64, L"%d", IsZoomed(g_hwndMain) ? 1 : 0);
        WritePrivateProfileStringW(L"ui", L"winmax", tmp, g_iniPath.c_str());
    }
}

/* ------------------------------------------------------------- 结果收尾 */
static void RefreshSelectionDefaults(void)
{
    for (int i = 0; i < 16 && i < (int)g_cats.size(); i++) {
        const CleanCategory &c = g_cats[i];
        g_sel[i] = (c.safe && c.available && c.size > 0 && c.risk != RISK_HIGH && !c.requiresAdmin);
        if (c.id == L"system-cache" && c.available && c.size > 0) g_sel[i] = true;
        if (c.id == L"browser-cache" && c.available && c.size > 0) g_sel[i] = true;
    }
}

/* ------------------------------------------------------------- DPI 支持 */
static void ApplyDpi(HWND hwnd)
{
    UINT dpi = 96;
    typedef UINT (WINAPI *PFN_GDFW)(HWND);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");

    if (user32) {
        PFN_GDFW pGet = (PFN_GDFW)GetProcAddress(user32, "GetDpiForWindow");
        if (pGet) dpi = pGet(hwnd);
    }
    if (dpi == 0) dpi = 96;
    g_dpi = dpi;
    g_scale = (int)(dpi * 100.0 / 96.0 + 2.5);
    g_scale = (g_scale / 5) * 5;
    if (g_scale < 100) g_scale = 100;
    if (g_scale > 250) g_scale = 250;
    g_f = (float)g_scale / 100.0f;
}

/* 悬停变化只重绘受影响的热区（新旧各一块，外扩几个像素吃掉描边）。
   找不到热区（比如控件刚被数据清掉）就退回整窗重绘。 */
static void InvalidateHotPair(HWND hwnd, int oldId, int newId)
{
    RECT ra, rb, u;
    BOOL has = FALSE;

    if (oldId && HotRect(oldId, &ra)) { u = ra; has = TRUE; }
    if (newId && HotRect(newId, &rb)) {
        if (!has) { u = rb; has = TRUE; }
        else {
            u.left   = ra.left   < rb.left   ? ra.left   : rb.left;
            u.top    = ra.top    < rb.top    ? ra.top    : rb.top;
            u.right  = ra.right  > rb.right  ? ra.right  : rb.right;
            u.bottom = ra.bottom > rb.bottom ? ra.bottom : rb.bottom;
        }
    }
    if (!has) { InvalidateRect(hwnd, NULL, FALSE); return; }
    u = Expand(u, PX(10));
    InvalidateRect(hwnd, &u, FALSE);
}

/* ------------------------------------------------------------- 窗口过程 */
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE:
        g_hwndMain = hwnd;
        ApplyDpi(hwnd);
        RebuildFonts();
        LoadSettings();
        ComputeThemeTarget();
        g_th = g_thTo;
        g_accent = g_accentTo;
        BackendInit();
        g_cats = BuildCatalog();
        /* 还原本窗口上次的位置和尺寸（超出屏幕时退回居中） */
        if (g_winW > 0 && g_winH > 0) {
            RECT want = { 0, 0, 0, 0 };
            RECT work = { 0, 0, 0, 0 };
            MONITORINFO mi;
            HMONITOR mon;
            int w = g_winW, h = g_winH;
            if (w < PX(1000)) w = PX(1000);
            if (h < PX(660)) h = PX(660);
            want.left = (g_winX == INT_MIN) ? 0 : g_winX;
            want.top = (g_winY == INT_MIN) ? 0 : g_winY;
            want.right = want.left + w;
            want.bottom = want.top + h;
            mon = MonitorFromRect(&want, MONITOR_DEFAULTTONULL);
            if (mon) {
                ZeroMemory(&mi, sizeof(mi));
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(mon, &mi)) work = mi.rcWork;
                if (want.right > work.right) OffsetRect(&want, work.right - want.right, 0);
                if (want.bottom > work.bottom) OffsetRect(&want, 0, work.bottom - want.bottom);
                if (want.left < work.left) OffsetRect(&want, work.left - want.left, 0);
                if (want.top < work.top) OffsetRect(&want, 0, work.top - want.top);
                SetWindowPos(hwnd, NULL, want.left, want.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        SetTimer(hwnd, 11, 16, NULL);
        return 0;

    case WM_DPICHANGED:
        {
            RECT *prc = (RECT *)lParam;
            ApplyDpi(hwnd);
            RebuildFonts();
            if (prc) SetWindowPos(hwnd, NULL, prc->left, prc->top,
                                  prc->right - prc->left, prc->bottom - prc->top,
                                  SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_GETMINMAXINFO:
        {
            MINMAXINFO *mmi = (MINMAXINFO *)lParam;
            MONITORINFO mi;
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            mmi->ptMinTrackSize.x = PX(1000);
            mmi->ptMinTrackSize.y = PX(660);
            /* 最大化时贴齐工作区（留出任务栏），且窗框刚好等于工作区，避免边上露黑条 */
            ZeroMemory(&mi, sizeof(mi));
            mi.cbSize = sizeof(mi);
            if (mon && GetMonitorInfoW(mon, &mi)) {
                /* 实测 Windows 对无边框窗口不做形框补偿：位置/尺寸按字面生效，直接对齐工作区 */
                mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
            }
        }
        return 0;

    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
            /* 最大化时把客户区压回工作区，否则会盖住任务栏、四边也露不出阴影边 */
            NCCALCSIZE_PARAMS *np = (NCCALCSIZE_PARAMS *)lParam;
            if (IsZoomed(hwnd)) {
                MONITORINFO mi;
                HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                ZeroMemory(&mi, sizeof(mi));
                mi.cbSize = sizeof(mi);
                if (mon && GetMonitorInfoW(mon, &mi))
                    np->rgrc[0] = mi.rcWork;
            }
        }
        return 0;

    case WM_NCHITTEST:
        {
            RECT rc;
            POINT pt;
            LRESULT def = DefWindowProcW(hwnd, msg, wParam, lParam);
            int edge = PX(6);

            if (IsZoomed(hwnd)) return def;
            GetClientRect(hwnd, &rc);
            pt.x = GET_X_LPARAM(lParam);
            pt.y = GET_Y_LPARAM(lParam);
            ScreenToClient(hwnd, &pt);

            /* 先判四角，再判四边，否则角上只能拿到单方向缩放 */
            if (pt.x < edge && pt.y < edge) return HTTOPLEFT;
            if (pt.x >= rc.right - edge && pt.y < edge) return HTTOPRIGHT;
            if (pt.x < edge && pt.y >= rc.bottom - edge) return HTBOTTOMLEFT;
            if (pt.x >= rc.right - edge && pt.y >= rc.bottom - edge) return HTBOTTOMRIGHT;
            if (pt.x < edge) return HTLEFT;
            if (pt.x >= rc.right - edge) return HTRIGHT;
            if (pt.y < edge) return HTTOP;
            if (pt.y >= rc.bottom - edge) return HTBOTTOM;

            if (pt.y < ChromeHeight() && pt.x < rc.right - PX(44) * 3) return HTCAPTION;
            return HTCLIENT;
        }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        Paint(hwnd);
        return 0;

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            if (!g_resizing) {
                EnsureFramebuffer(LOWORD(lParam), HIWORD(lParam));
            }
            ClampScroll();
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_ENTERSIZEMOVE:
        g_resizing = TRUE;
        return 0;

    case WM_EXITSIZEMOVE:
        g_resizing = FALSE;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_SIZING:
        g_bgDirty = TRUE;
        return 0;

    case WM_MOUSEMOVE:
        {
            int hit = HitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (hit != g_hover) {
                int old = g_hover;
                g_hover = hit;
                InvalidateHotPair(hwnd, old, hit);
            }
            {
                TRACKMOUSEEVENT tme;
                ZeroMemory(&tme, sizeof(tme));
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
            }
        }
        return 0;

    case WM_MOUSELEAVE:
        if (g_hover) {
            int old = g_hover;
            g_hover = ID_NONE;
            InvalidateHotPair(hwnd, old, ID_NONE);
        }
        return 0;

    case WM_SETCURSOR:
        {
            /* WM_SETCURSOR 的 lParam 是屏幕坐标，HitTest 用的是客户区坐标，要先换算 */
            POINT pt;
            int hit;
            pt.x = GET_X_LPARAM(lParam);
            pt.y = GET_Y_LPARAM(lParam);
            ScreenToClient(hwnd, &pt);
            hit = HitTest(pt.x, pt.y);
            if (hit != ID_NONE && hit != ID_MIN && hit != ID_MAX && hit != ID_CLOSE) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
        }
        break;

    case WM_LBUTTONDOWN:
        {
            int hit = HitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            g_pressId = hit;
            SetCapture(hwnd);
            if (hit == ID_T_SEARCH) g_searchFocus = true;
            else if (hit != ID_NONE || g_searchFocus) g_searchFocus = false;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        {
            int hit = HitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            int pressed = g_pressId;
            g_pressId = 0;
            ReleaseCapture();
            if (hit == pressed && hit != ID_NONE) DoClick(hwnd, hit);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_MOUSEWHEEL:
        if (!g_modal) {
            short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (g_mode == MODE_TARGET) {
                int maxS = g_tContentH - g_tListH;
                if (maxS < 0) maxS = 0;
                g_tScrollTarget -= (int)(delta / 120) * PX(64);
                if (g_tScrollTarget < 0) g_tScrollTarget = 0;
                if (g_tScrollTarget > maxS) g_tScrollTarget = maxS;
                SetTimer(hwnd, 11, 16, NULL);
            } else {
                g_scrollTarget -= (int)(delta / 120) * PX(52);
                ClampScroll();
                SetTimer(hwnd, 11, 16, NULL);   /* 简单/高级页同样要起动画定时器，否则滚轮只走一步就停住 */
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            if (g_modal) CloseModal();
            else if (g_searchFocus) { g_searchFocus = false; InvalidateRect(hwnd, NULL, FALSE); }
            return 0;
        }
        if (g_searchFocus) {
            if (wParam == VK_BACK) {
                if (!g_query.empty()) { g_query.pop_back(); InvalidateRect(hwnd, NULL, FALSE); }
                return 0;
            }
            if (wParam == VK_RETURN) {
                g_searchFocus = false;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        }
        if (wParam == VK_TAB) {
            int i, cur = -1, next = 0;
            for (i = 0; i < g_hotN; i++) if (g_hot[i].id == g_focusId) cur = i;
            next = (cur + 1) % (g_hotN > 0 ? g_hotN : 1);
            if (g_hotN > 0) g_focusId = g_hot[next].id;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wParam == VK_RETURN) {
            int target = g_hover ? g_hover : g_focusId;
            if (target) DoClick(hwnd, target);
            return 0;
        }
        break;

    case WM_CHAR:
        if (g_searchFocus) AppendSearchChar((wchar_t)wParam);
        return 0;

    case WM_IME_CHAR:
        if (g_searchFocus) AppendSearchChar((wchar_t)wParam);
        return 0;

    case WM_TIMER:
        if (wParam == 7) {
            InvalidateRect(hwnd, NULL, FALSE);
            if (g_themeT >= 1000) KillTimer(hwnd, 7);
            return 0;
        }
        if (wParam == 11) {
            if (g_pageT >= 1000 && g_scroll == g_scrollTarget && g_tScroll == g_tScrollTarget) {
                KillTimer(hwnd, 11);
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wParam == 13) {
            /* 关窗收尾轮询：后台任务退出（句柄被 WorkerJoin 清空）后才真正销毁窗口 */
            if (!g_closePending) { KillTimer(hwnd, 13); return 0; }
            if (!g_workerThread) {
                KillTimer(hwnd, 13);
                g_closePending = false;
                FinalizeClose(hwnd);
            }
            return 0;
        }
        break;

    case WM_APP_PROGRESS:
        {
            ProgressMsg *m = (ProgressMsg *)lParam;
            if (m) {
                if (m->kind == 0) { g_scanPct = m->percent; g_scanText = m->text; }
                else if (m->kind == 1) { g_cleanPct = m->percent; g_cleanText = m->text; }
                else if (m->kind == 2 || m->kind == 3) { g_tgtPct = m->percent; g_tgtText = m->text; }
                delete m;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_APP_SCANDONE:
        {
            ScanPack *pack = (ScanPack *)lParam;
            WorkerJoin();
            if (pack) {
                if (pack->ids.empty()) {
                    if (!pack->cats.empty()) g_cats = pack->cats;
                    RefreshSelectionDefaults();
                } else {
                    /* 局部重测：按分类下标回填，其余分类保持原值 */
                    for (size_t k = 0; k < pack->ids.size() && k < pack->cats.size(); k++) {
                        int idx = pack->ids[k];
                        if (idx < 0 || idx >= (int)g_cats.size()) continue;
                        g_cats[idx] = pack->cats[k];
                        if (!g_cats[idx].available || g_cats[idx].size <= 0) g_sel[idx] = false;
                    }
                }
                g_scanDone = TRUE;
                g_scanning = FALSE;
                g_scanPct = 100;
                g_scannedAt = pack->scannedAt;
                {
                    i64 total = 0;
                    for (size_t i = 0; i < g_cats.size(); i++) {
                        if (!g_cats[i].safe) continue;
                        if (g_cats[i].available) total += g_cats[i].size;
                    }
                    SetStatus(g_cancelRequest ? L"扫描已取消"
                              : (total > 0 ? (L"扫描完成，可安全清理 " + FmtBytes(total)) : L"扫描完成，磁盘很干净"), 0);
                    if (!g_cancelRequest && g_scanStartTick) {
                        DWORD ms = GetTickCount() - g_scanStartTick;
                        wchar_t sec[32];
                        swprintf(sec, 32, L"%.1f", (double)ms / 1000.0);
                        SetStatus(g_statusText + L" · 用时 " + sec + L" 秒", 0);
                    }                }
                delete pack;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_APP_CLEANDONE:
        {
            CleanPack *pack = (CleanPack *)lParam;
            std::vector<int> ids;
            WorkerJoin();
            if (pack) {
                g_result = pack->result;
                ids = pack->ids;
                g_hasResult = TRUE;
                g_resultMode = g_mode;
                g_cleaning = FALSE;
                g_cleanPct = 100;
                SetStatus(L"清理完成，释放 " + FmtBytes(g_result.freed), g_result.failed ? 2 : 0);
                delete pack;
                /* 只重测刚清理过的几类，不再整轮扫描（原来要再跑一次全量） */
                if (g_closePending) {
                    g_scanning = FALSE;     /* 正在收尾关窗：不再起新的重测任务 */
                } else {
                    g_scanning = TRUE;
                    g_scanPct = 0;
                    g_scanText = L"正在更新体积数据…";
                    if (ids.empty()) {
                        if (!StartScan(hwnd)) g_scanning = FALSE;
                    } else {
                        if (!StartScanSubset(hwnd, ids)) g_scanning = FALSE;
                    }
                }
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_APP_TGTDONE:
        {
            TargetPack *pack = (TargetPack *)lParam;
            WorkerJoin();
            if (pack) {
                g_roots = pack->roots;
                g_tgtBase = pack->baseDir;
                g_tgtMapFile = pack->mapFile;
                g_tgtScanDone = TRUE;
                g_tgtScanning = FALSE;
                g_tgtPct = 100;
                g_tgtScannedAt = pack->scannedAt;
                {
                    BOOL found = FALSE;
                    for (size_t i = 0; i < g_roots.size(); i++)
                        if (g_roots[i].scope == g_activeScope) found = TRUE;
                    if (!found && !g_roots.empty()) g_activeScope = g_roots[0].scope;
                }
                g_rowNames.clear();
                g_rowScopes.clear();
                /* 重扫后已消失或已变为不可选的目录，要从未选择里剔除：
                   否则“已选 N 项”包含无效名字、弹窗清单与实际目录对不上，送去移回收站才报失败 */
                for (size_t i = 0; i < g_roots.size(); i++) {
                    std::vector<std::wstring> *sel = ScopeSelection(g_roots[i].scope);
                    if (!sel || sel->empty()) continue;
                    std::vector<std::wstring> keep;
                    for (size_t k = 0; k < sel->size(); k++) {
                        for (size_t j = 0; j < g_roots[i].entries.size(); j++) {
                            const DirEntry &e = g_roots[i].entries[j];
                            if (!e.blocked && e.name == (*sel)[k]) { keep.push_back(e.name); break; }
                        }
                    }
                    sel->swap(keep);
                }
                SetStatus(L"已读取 " + std::to_wstring(pack->totalDirs) + L" 个子目录", 0);
                delete pack;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_APP_TRASHDONE:
        {
            TrashResult *res = (TrashResult *)lParam;
            WorkerJoin();
            if (res) {
                g_trashResult = *res;
                g_hasTrashResult = TRUE;
                g_tgtTrashing = FALSE;
                g_tgtPct = 100;

                /* 已移走的目录从列表与选择里摘掉 */
                if (!g_trashResult.trashed.empty()) {
                    DirRoot *root = ActiveRoot();
                    if (root) {
                        for (size_t i = 0; i < g_trashResult.trashed.size(); i++) {
                            for (size_t k = 0; k < root->entries.size(); k++) {
                                if (root->entries[k].name == g_trashResult.trashed[i].name) {
                                    root->entries.erase(root->entries.begin() + k);
                                    break;
                                }
                            }
                        }
                    }
                    ScopeSelection(g_trashResult.scope)->clear();
                }
                SetStatus(g_trashResult.failed > 0
                          ? (L"已移入回收站 " + std::to_wstring(g_trashResult.moved) + L" 项，"
                             + std::to_wstring(g_trashResult.failed) + L" 项跳过")
                          : (L"已移入回收站 " + std::to_wstring(g_trashResult.moved) + L" 项"),
                          g_trashResult.failed > 0 ? 2 : 0);
                delete res;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_CLOSE:
        /* 扫描/清理中关窗：先请求取消，但绝不带超时硬杀后台线程——
           销毁窗口后进程随即退出会直接掐断正在删除/移动的线程，可能留下半残目录。
           这里改为进入“收尾中”状态，由定时器 13 轮询，后台任务真正退出后才销毁窗口。 */
        if (g_closePending) return 0;
        if (AnyBusy()) {
            RequestCancel();
            g_closePending = true;
            g_pressId = 0;
            g_hover = ID_NONE;
            if (g_modal) CloseModal();
            SetStatus(L"正在取消并等待后台任务安全收尾…", 1);
            SetTimer(hwnd, 13, 120, NULL);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        FinalizeClose(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ------------------------------------------------------------------- 入口 */
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdLine, int nShow)
{
    WNDCLASSEXW wc;
    HWND hwnd;
    MSG msg;
    HICON icon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                  GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON iconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    (void)hPrev;

    /* 单实例：已有实例在跑就把它的窗口提到前面，自己直接退出。
       但 ElevateToAdmin 拉起的提权新进程带 --elevated：旧进程此时可能还没释放互斥体，
       若也走“已有实例就退出”会和旧进程双双退出，提权后反而没有窗口，所以对它放行。 */
    {
        bool elevatedLaunch = (cmdLine && std::wstring(cmdLine).find(L"--elevated") != std::wstring::npos);
        HANDLE once = CreateMutexW(NULL, FALSE, L"Local\\QingXiaCleanerNative.SingleInstance");
        if (once && GetLastError() == ERROR_ALREADY_EXISTS && !elevatedLaunch) {
            HWND prev = FindWindowW(L"QingXiaCleanerNative", NULL);
            if (prev) {
                if (IsIconic(prev)) ShowWindow(prev, SW_RESTORE);
                else ShowWindow(prev, SW_SHOW);
                SetForegroundWindow(prev);
            }
            CloseHandle(once);
            return 0;
        }
        /* 句柄故意留到进程退出，靠系统释放 */
        (void)once;
    }

    /* 让 DWM 使用圆角（Win11） */
    typedef HRESULT (WINAPI *PFN_DWA)(HWND, DWORD, const void *, DWORD);
    PFN_DWA pDwm = NULL;
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) pDwm = (PFN_DWA)GetProcAddress(dwm, "DwmSetWindowAttribute");

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"QingXiaCleanerNative";
    wc.hIcon = icon;
    wc.hIconSm = iconSm;
    if (!RegisterClassExW(&wc)) return 1;

    {
        int w = 1180, h = 800;
        RECT r = { 0, 0, w, h };
        int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"清匣 Cleaner",
                               WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_CLIPCHILDREN,
                               (sw - w) / 2, (sh - h) / 2, w, h,
                               NULL, NULL, hInst, NULL);
        if (!hwnd) return 1;
        (void)r;
    }

    if (pDwm) {
        DWORD pref = 2; /* DWMWCP_ROUND */
        pDwm(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof(pref));
    }

    ShowWindow(hwnd, g_winMax ? SW_MAXIMIZE : nShow);
    UpdateWindow(hwnd);

    /* 启动后自动扫描一次，界面立即有内容 */
    g_scanning = true;
    g_scanPct = 0;
    g_scanText = L"准备扫描…";
    if (!StartScan(hwnd)) g_scanning = false;
    SetStatus(L"正在扫描…", 1);

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
