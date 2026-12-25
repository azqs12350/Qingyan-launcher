/* ============================================================================
 *  清匣 · C++ 原生版 —— 共用声明
 *  界面沿用 E:\C++ 设置界面的玻璃拟态框架（自写 SDF 光栅器 + 玻璃面板），
 *  业务与按钮布局沿用原 Electron 版 Cleaner。
 * ==========================================================================*/
#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <windowsx.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>

typedef long long i64;

/* ---------------------------------------------------------------- 基础度量 */
extern float g_f;
extern int   g_scale;
extern UINT  g_dpi;

#define PX(v) ((int)((double)(v) * g_f + 0.5))

inline DWORD ARGB(int a, int r, int g, int b)
{
    return ((DWORD)(BYTE)a << 24) | ((DWORD)(BYTE)r << 16) | ((DWORD)(BYTE)g << 8) | (DWORD)(BYTE)b;
}
inline DWORD AHEX(int a, unsigned hex)
{
    return ARGB(a, (hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF);
}
inline DWORD OPQ(unsigned hex) { return AHEX(255, hex); }

inline int A_OF(DWORD c) { return (int)((c >> 24) & 0xFF); }
inline int R_OF(DWORD c) { return (int)((c >> 16) & 0xFF); }
inline int G_OF(DWORD c) { return (int)((c >> 8) & 0xFF); }
inline int B_OF(DWORD c) { return (int)(c & 0xFF); }

/* GDI 文字不认 alpha：带 alpha 的文字色先压到等效底色上 */
inline DWORD FlattenOver(DWORD c, DWORD base)
{
    int a = A_OF(c);
    if (a >= 255) return c;
    int ia = 255 - a;
    return ARGB(255,
                (R_OF(c) * a + R_OF(base) * ia) / 255,
                (G_OF(c) * a + G_OF(base) * ia) / 255,
                (B_OF(c) * a + B_OF(base) * ia) / 255);
}

/* ------------------------------------------------------------------ 主题色 */
struct Theme {
    DWORD text, sub, sub2;
    DWORD panelT, panelB, panelEdge;
    DWORD sideT, sideB, sideEdge;
    DWORD chromeT, chromeB;
    DWORD line, field, hover, knob, groove;
    DWORD bgA, bgB;
    DWORD blob[4];
};

extern Theme g_th, g_thFrom, g_thTo;
extern DWORD g_accent, g_accentFrom, g_accentTo;
extern int   g_themeT;      /* 0~1000 配色过渡进度 */
extern int   g_palIdx;      /* 8 套主题：0 夜幕 1 石墨 2 深海 3 紫霭 4 樱雾 5 晨曦 6 苔原 7 霓虹 */

int          PaletteCount(void);
const wchar_t *PaletteName(int i);
void         PaletteInit(void);
void         ComputeThemeTarget(void);
void         BeginThemeTransition(HWND hwnd);
void         ApplyThemeNow(void);
void         GlassPanel(RECT r, int rad, DWORD topC, DWORD botC, DWORD edge, BOOL shadow, int glowR);

/* --------------------------------------------------------- 帧缓冲 & 光栅器 */
extern HDC     g_dc;
extern HBITMAP g_bmp, g_bmpOld;
extern BYTE   *g_px;
extern int     g_w, g_h, g_pitch;
extern int     g_cl, g_ct, g_cr, g_cb;
extern RECT    g_pclip;
extern BOOL    g_resizing, g_inSizeMove;
extern BOOL    g_bgDirty;

void EnsureFramebuffer(int w, int h);
void ClipApply(RECT r);
void BlendPx(int x, int y, int r, int g, int b, int a);
void RectFill(int x, int y, int w, int h, DWORD c);
void RRFill(RECT r, int rad, DWORD cTop, DWORD cBot);
void RRStroke(RECT r, int rad, int wWidth, DWORD c);
void RRGlow(RECT r, int rad, int range, DWORD c, int dy);
void CircleFill(int cx, int cy, int d, DWORD c);
void CircleRing(int cx, int cy, int d, int ww, DWORD c);
void CircleGlow(int cx, int cy, int d, DWORD c);
void VGradFill(int x, int y, int w, int h, DWORD cTop, DWORD cBot);
void BuildBackground(int w, int h);
void ComposeBackground(int w, int h, const RECT *area = NULL);
void FreeBackground(void);

/* ------------------------------------------------------------------- 字体 */
extern HFONT fBody, fBold, fSmall, fTiny, fPage, fSection, fHero, fBrand;
void RebuildFonts(void);
void DrawStr(RECT r, const std::wstring &s, DWORD c, HFONT f, UINT fmt);
void StrokeLine(int x0, int y0, int x1, int y1, int ww, DWORD c);
void SectionText(int x, int y, int w, const std::wstring &s, DWORD c);
int  TextWidth(const std::wstring &s, HFONT f);
int  TextHeight(HFONT f);

/* --------------------------------------------------------------- 命中区域 */
#define MAXHOT 900
struct Hot { RECT r; int id; };
extern Hot g_hot[MAXHOT];
extern int g_hotN, g_hover, g_active;
extern int g_pressId, g_focusId;

void HotAdd(int id, RECT r);
BOOL HotRect(int id, RECT *out);
extern BOOL g_hotCollect;   /* 局部重绘时关掉，避免热区表重复堆积 */
int  HitTest(int x, int y);
RECT Expand(RECT r, int d);
RECT RcIsect(RECT a, RECT b);

/* --------------------------------------------------------------- 控件 ID */
enum {
    ID_NONE = 0,
    ID_NAV1 = 10, ID_NAV2, ID_NAV3,
    ID_MIN = 20, ID_MAX, ID_CLOSE,
    ID_DOT0 = 30,                   /* 30~37 主题色点 */
    ID_ELEVATE = 40,
    ID_EXCLUDE = 45,                /* 侧栏「排除名单」 */
    ID_S_PRIMARY = 50, ID_S_RESCAN,
    ID_A_RESCAN = 55, ID_A_SELECTALL, ID_A_CLEAN,
    ID_A_CAT0 = 60,                 /* 60~64 分类卡片 */
    ID_A_OPEN0 = 70,                /* 70~74 分类“打开目录” */
    ID_T_TAB0 = 80,                 /* 80~83 根标签页 */
    ID_T_SORT = 90, ID_T_OPENBASE, ID_T_SCAN, ID_T_SELECTALL, ID_T_CLEAR, ID_T_TRASH,
    ID_T_SEARCH = 100, ID_T_SEARCHCLR,
    ID_M_CANCEL = 110, ID_M_CONFIRM,
    ID_T_ROW_CHECK = 200,           /* 200~399 列表勾选 */
    ID_T_ROW_OPEN = 400             /* 400~599 列表打开 */
};

/* ---------------------------------------------------------------- 业务流程 */
enum { MODE_SIMPLE = 0, MODE_ADVANCED, MODE_TARGET };
enum { RISK_LOW = 0, RISK_MEDIUM, RISK_HIGH };
enum { TK_DIR = 0, TK_FILES, TK_RECYCLE, TK_FILE, TK_FILEANY, TK_WINOLD };
enum { ADV_SAFE = 0, ADV_CAUTION, ADV_AVOID };
enum { RK_NORMAL = 0, RK_CAUTION, RK_SENSITIVE, RK_PROTECTED, RK_UNMAPPED };

struct CleanTarget {
    std::wstring label, path, note;
    int  kind;
    bool admin, exists, truncated;
    i64  size, files;
    int  errors;
};

struct CleanCategory {
    std::wstring id, name, desc;
    int  risk;
    bool safe, admin, available, requiresAdmin, truncated;
    std::vector<CleanTarget> targets;
    i64  size, files;
};

struct CleanReport {
    std::wstring name, note;
    i64 freed, files;
    int failed;
    std::vector<std::pair<std::wstring, std::wstring> > failures;
};

struct CleanResult {
    i64 freed, files;
    int failed;
    std::wstring cleanedAt;
    std::vector<CleanReport> reports;
};

struct DirEntry {
    std::wstring name, displayName, description, category, type, reason, mtime;
    int  advice, risk;
    bool mapped, blocked, sized;
    i64  size, files;
    int  errors;
    bool truncated;
};

struct DirRoot {
    std::wstring scope, label, dir, error;
    bool measured;
    std::vector<DirEntry> entries;
};

struct TrashResult {
    std::wstring scope, label, baseDir, error;
    int  moved, failed;
    i64  totalSize;
    std::vector<DirEntry> trashed;
    std::vector<std::pair<std::wstring, std::wstring> > failures;
};

struct ScanPack {
    std::vector<CleanCategory> cats;
    std::vector<int> ids;          /* 与 cats 一一对应；空表示整表替换 */
    std::wstring scannedAt, error;
};

struct CleanPack {
    CleanResult result;
    std::vector<int> ids;          /* 这次清理 involvement 的分类下标，用于局部刷新 */
    std::wstring error;
};

struct TargetPack {
    std::vector<DirRoot> roots;
    std::wstring baseDir, mapFile, scannedAt, error;
    int totalDirs;
};

struct ProgressMsg {
    int kind;          /* 0 扫描 1 清理 2 指定扫描 3 移入回收站 */
    int percent;
    std::wstring text;
};

#define WM_APP_PROGRESS  (WM_APP + 1)
#define WM_APP_SCANDONE  (WM_APP + 2)
#define WM_APP_CLEANDONE (WM_APP + 3)
#define WM_APP_TGTDONE   (WM_APP + 4)
#define WM_APP_TRASHDONE (WM_APP + 5)

/* ---------------------------------------------------------------- 全局状态 */
extern int  g_mode;
extern bool g_admin;
extern bool g_scanDone, g_selectionInit;
extern bool g_sel[16];
extern std::wstring g_scannedAt;
extern bool g_scanning, g_cleaning;
extern int  g_scanPct, g_cleanPct;
extern std::wstring g_scanText, g_cleanText;
extern std::vector<CleanCategory> g_cats;
extern CleanResult g_result;
extern bool g_hasResult;
extern int  g_resultMode;               /* 结果面板显示在哪个视图 */

extern std::vector<DirRoot> g_roots;
extern std::wstring g_tgtBase, g_tgtMapFile, g_tgtScannedAt, g_activeScope, g_query;
extern bool g_tgtScanDone, g_tgtScanning, g_tgtTrashing, g_sortSize;
extern int  g_tgtPct;
extern std::wstring g_tgtText;
extern std::vector<std::wstring> g_selNames[4];
extern TrashResult g_trashResult;
extern bool g_hasTrashResult;

extern std::wstring g_statusText;
extern int  g_statusTone;               /* 0 正常 1 忙 2 警告 */

extern bool g_modal;
extern int  g_modalKind;                /* 0 清理确认 1 回收站确认 */
extern int  g_dlgT;
extern std::vector<std::pair<std::wstring, std::wstring> > g_modalRows; /* 名称, 大小 */
extern std::wstring g_modalTitle, g_modalSubtitle, g_modalTotalLabel, g_modalTotal, g_modalNote, g_modalConfirmText;

extern bool g_searchFocus;
extern std::wstring g_searchBuffer;      /* 与 g_query 同步 */

/* 动画/滚动 */
extern int g_scroll, g_scrollTarget, g_contentH, g_viewH;
extern int g_tScroll, g_tScrollTarget, g_tListH, g_tContentH;
extern int g_navAnimFrom, g_navT, g_pageT;
extern int g_rippleId, g_rippleX, g_rippleY, g_rippleMaxR, g_rippleT;
extern int g_animId, g_animFrom, g_animT;

/* ---------------------------------------------------------------- 界面骨架 */
int  ChromeHeight(void);
int  SideWidth(void);
int  RowHeight(void);
void Paint(HWND hwnd);
void PaintContent(RECT rc);
void PaintSidebar(RECT rc);
void PaintTitleBar(RECT rc, HWND hwnd);
void PaintStatusBar(RECT rc);
void PaintModal(RECT rc);
void HoverRepaint(HWND hwnd, int oldId, int newId);
void ClampScroll(void);
void ReleaseResources(void);

int  PageSimple(int x, int y, int w);
int  PageAdvanced(int x, int y, int w);
int  PageTarget(int x, int y, int w, int availH);

/* ------------------------------------------------------------------ 控件 */
enum { BTN_PRIMARY = 0, BTN_GHOST, BTN_DANGER, BTN_GHOST_SM, BTN_PRIMARY_SM, BTN_DANGER_SM };
int  ButtonWidth(const std::wstring &label, int style);
void DrawButton(RECT r, int id, const std::wstring &label, int style, BOOL enabled);
void DrawCheck(RECT r, int id, BOOL checked, BOOL enabled);
int  DrawPill(int x, int y, const std::wstring &label, DWORD fg, DWORD bg, DWORD edge);
void DrawProgressBar(RECT r, int percent, BOOL slim);
void DrawScrollBar(RECT rc);

/* 矢量小图标（全部走同一套 SDF 光栅器，保证和面板同样的抗锯齿观感） */
void IconWarn(int cx, int cy, int size, DWORD c);
void IconFolder(int x, int y, int size, DWORD c);
void IconOpen(int x, int y, int size, DWORD c);
void IconSearch(int x, int y, int size, DWORD c);
void IconNav(int cx, int cy, int kind, DWORD c);
void IconTrash(int cx, int cy, int size, DWORD c);
void IconCheckMark(int cx, int cy, int size, DWORD c);
void IconDots(int x, int y, int size, DWORD c);

/* ------------------------------------------------------------- 后端接口 */
void BackendInit(void);
bool DetectAdmin(void);
void ElevateToAdmin(HWND hwnd);
bool StartScan(HWND hwnd);
bool StartScanSubset(HWND hwnd, const std::vector<int> &ids);
bool StartClean(HWND hwnd, const std::vector<int> &ids);
bool StartTargetScan(HWND hwnd);
bool StartTrash(HWND hwnd, const std::wstring &scope, const std::vector<std::wstring> &names);
void InvalidateMeasureCache(void);
void OpenPath(const std::wstring &path);
void OpenRecycleBin(void);
/* 取消与收尾：关窗前请求取消，并等后台线程退出，避免删到一半 */
extern volatile LONG g_cancelRequest;
extern HANDLE g_workerThread;
extern DWORD  g_scanStartTick;
void RequestCancel(void);
bool WaitWorkerDone(DWORD ms);
std::vector<CleanCategory> BuildCatalog(void);
std::wstring HomeDir(void);
/* 用户排除名单（exclude.txt） */
bool ExcludeHit(const std::wstring &path);
int  ExcludeCount(void);
std::wstring ExcludeFile(void);
void ExcludeEnsureFile(void);

/* ----------------------------------------------------------------- 工具函数 */
std::wstring FmtBytes(i64 bytes);
std::wstring FmtNum(i64 value);
std::wstring FmtClock(const std::wstring &isoLikeTag);
std::wstring NowClock(void);
std::wstring CurrentTimeTag(void);
void SetStatus(const std::wstring &text, int tone);

/* 列表可见行（当前根 + 搜索过滤 + 排序） */
std::vector<DirEntry *> VisibleEntries(void);
DirRoot *ActiveRoot(void);
int  ScopeIndex(const std::wstring &scope);
std::vector<std::wstring> *ScopeSelection(const std::wstring &scope);
BOOL CategoryIsSelectable(int i);
i64  SelectedCategorySize(void);

/* 绘制列表时回填的行索引：id - ID_T_ROW_* 即可定位到当前可见行 */
extern std::vector<std::wstring> g_rowNames, g_rowScopes;
extern int g_rowLimit;
