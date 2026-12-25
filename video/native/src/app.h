// 闪电下载 · 原生 C++ 版（Win32 + 自写 SDF 光栅器 + 玻璃拟态）
// 界面骨架沿用 E:\C++ 的玻璃拟态框架，业务逻辑沿用原 Electron 版的 Python 后端。
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <math.h>
#include <string.h>
#include <string>
#include <vector>

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif
#ifndef GET_WHEEL_DELTA_WPARAM
#define GET_WHEEL_DELTA_WPARAM(wp) ((short)HIWORD(wp))
#endif
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSELEAVE
#define WM_MOUSELEAVE 0x02A3
#endif

// ------------------------------------------------------------------ 度量
extern float g_f;
extern int   g_scale;
extern UINT  g_dpi;
#define PX(v) ((int)((v) * g_f + 0.5f))

#define ARGB(a, r, g, b) \
    ((DWORD)(((DWORD)(BYTE)(a) << 24) | ((DWORD)(BYTE)(r) << 16) | \
             ((DWORD)(BYTE)(g) << 8) | (DWORD)(BYTE)(b)))
#define AHEX(a, hex) ARGB(a, ((hex) >> 16) & 0xFF, ((hex) >> 8) & 0xFF, (hex) & 0xFF)
#define OPQ(hex)     AHEX(255, hex)

inline int A_OF(DWORD c) { return (int)((c >> 24) & 0xFF); }
inline int R_OF(DWORD c) { return (int)((c >> 16) & 0xFF); }
inline int G_OF(DWORD c) { return (int)((c >> 8) & 0xFF); }
inline int B_OF(DWORD c) { return (int)(c & 0xFF); }

DWORD flattenOver(DWORD c, DWORD base);

// ------------------------------------------------------------------ 主题
struct Theme {
    DWORD text, sub, faint;
    DWORD panelT, panelB, panelEdge;
    DWORD chromeT, chromeB;
    DWORD line, field, fieldEdge, hover, knob, groove, fieldText;
    DWORD bgA, bgB;
    DWORD blob[4];
};
extern Theme g_th;
extern DWORD g_accent;         // 当前强调色（平台色）
extern DWORD g_accentBase;     // 默认薰衣草强调色

// 平台色
extern const DWORD PLATFORM_COLORS[5];

// ------------------------------------------------------------------ 帧缓冲 / 光栅
extern HDC   g_dc;
extern BYTE *g_px;
extern int   g_w, g_h, g_pitch;
extern int   g_cl, g_ct, g_cr, g_cb;
extern RECT  g_pclip;

RECT rcIsect(RECT a, RECT b);
void clipApply(RECT r);
void clipReset(void);
void ensureFramebuffer(int w, int h);
void blendPx(int x, int y, int r, int g, int b, int a);
void rectFill(int x, int y, int w, int h, DWORD c);
void rrFill(RECT r, int rad, DWORD cTop, DWORD cBot);
void rrStroke(RECT r, int rad, int wWidth, DWORD c);
void rrGlow(RECT r, int rad, int range, DWORD c, int dy);
void circleFill(int cx, int cy, int d, DWORD c);
void circleRing(int cx, int cy, int d, int ww, DWORD c);
void circleGlow(int cx, int cy, int d, DWORD c);
void vGradFill(int x, int y, int w, int h, DWORD cTop, DWORD cBot);
void radialBlob(int cx, int cy, int radius, DWORD c);
void noiseOverlay(int alpha);

void buildBackground(int w, int h);
extern BYTE *g_bgPx;
extern int   g_bgW, g_bgH;
extern BOOL  g_bgDirty;
void freeBackground(void);

// ------------------------------------------------------------------ 字体 / 文字
extern HFONT fBody, fBold, fSmall, fTiny, fPage, fSection, fMono, fMonoSm, fChip, fBtn;
void rebuildFonts(void);
void releaseFonts(void);
void txt(RECT r, const wchar_t *s, DWORD c, HFONT f, UINT fmt);
void txtClip(RECT r, const wchar_t *s, DWORD c, HFONT f, UINT fmt);
int  textW(HFONT f, const wchar_t *s);

void glassPanel(RECT r, int rad, DWORD topC, DWORD botC, DWORD edge, BOOL shadow, int glowR);
void computeTheme(void);
void applyRoundedCorners(HWND hwnd);

// ------------------------------------------------------------------ 状态
enum { PLAT_BILI = 0, PLAT_DOUYIN, PLAT_KUAISHOU, PLAT_XHS, PLAT_WEB };

enum {
    ID_NONE = 0,
    ID_MIN = 10, ID_MAX, ID_CLOSE,
    ID_SEG0 = 20,                       // 20..24 平台
    ID_ED_URL = 30, ID_ED_OUT, ID_ED_IMG_W, ID_ED_IMG_H,
    ID_ED_W = ID_ED_IMG_W, ID_ED_H = ID_ED_IMG_H,
    ID_SEL_QUALITY = 40, ID_SEL_THREADS = 41,
    ID_CHK_SUBS = 50, ID_CHK_IMAGES = 51,
    ID_BTN_PICK = 60, ID_BTN_OPEN1 = 61, ID_BTN_OPEN2 = 62,
    ID_BTN_COOKIE = 63, ID_BTN_STOP = 64, ID_BTN_START = 65,
    ID_LOG = 70,
    ID_DLG_OK = 90, ID_DLG_YES = 91, ID_DLG_NO = 92
};

enum LogKind { LK_LINE = 0, LK_DIM, LK_WARN, LK_OK, LK_FAIL, LK_ACCENT };

struct LogLine { std::wstring text; int kind; };

struct Layout {
    RECT rc;
    int  ch;          // 标题栏高度
    RECT seg;         // 平台切换
    RECT urlCard, urlField;
    RECT setCard;
    RECT actCard, progress, statusText;
    RECT logCard, logView;
    int  gap, padX;
};
extern Layout L;

extern HWND g_hwnd;
extern int  g_platform;
extern int  g_qualityIdx;
extern int  g_threadsIdx;
extern BOOL g_subs;
extern BOOL g_images;

extern std::wstring g_outDir;
extern std::wstring g_ytdlpVer, g_ffmpegPath;
extern BOOL g_ytdlpOk, g_ffmpegOk;
extern BOOL g_downloading, g_stopping;
extern double g_progress;          // 0..100
extern std::wstring g_statusText;
extern std::vector<LogLine> g_log;
extern int g_logScroll;            // 距底部的折行数
extern int g_logRows;              // 折行后的总行数（绘制时统计，供滚轮钳制）
extern BOOL g_logAutoScroll;

// Cookie 状态
struct CookieInfo {
    bool valid = false;
    bool hasLogin = false;
    int  ok = 0, total = 0;
    long long importedAt = 0;
    long long earliestExpires = 0;
    std::wstring cookiesTxt;
    bool platBili = false, platDouyin = false, platKs = false, platXhs = false;
};
extern CookieInfo g_cookie;
extern long long g_lastScanTick;   // GetTickCount64()

// 模态弹窗
struct Modal {
    int  type = 0;                 // 0 无 / 1 Cookie 报告 / 2 大会员提示 / 3 确认框
    std::wstring title;
    std::wstring sub;
    std::vector<LogLine> lines;
    int  icon = 0;                 // 0 无 / 1 成功 / 2 警告 / 3 失败
    BOOL twoButtons = FALSE;
    std::wstring yesLabel, noLabel; // 双按钮文案，空则用默认「继续 / 取消」
    int  scroll = 0;
    int  contentH = 0;
};
extern Modal g_modal;
extern int g_confirmAction;        // 1=关闭 Chrome 后扫 Cookie / 2=退出 / 3=选择 cookies.txt

// 下拉菜单
struct Popup {
    BOOL open = FALSE;
    int  id = 0;
    int  sel = 0;
    int  hover = -1;
    RECT anchor;
    std::vector<std::wstring> items;
};
extern Popup g_popup;

// 日志
void logAppend(const std::wstring &text, int kind);
void statusSet(const std::wstring &text);
void progressSet(double pct, const std::wstring &label);

// 编辑框
enum EditKind { ED_TEXT = 0, ED_URLS, ED_NUM };
struct EditSnap { std::wstring text; int caret = 0; int anchor = -1; };
struct Edit {
    std::wstring text;
    int  caret = 0;
    int  anchor = -1;      // 选区锚点（等于 caret 表示无选区）
    int  scroll = 0;       // 多行：首行索引；单行：水平像素
    BOOL multiline = FALSE;
    int  kind = ED_TEXT;
    std::wstring placeholder;
    int  maxLen = 0;
    std::vector<EditSnap> undo, redo;   // Ctrl+Z / Ctrl+Y 撤销重做栈
};
extern Edit g_edUrl, g_edOut, g_edW, g_edH;
extern int  g_focusEdit;           // 当前编辑框 ID
extern BOOL g_caretOn;

int  editDraw(int id, Edit &e, RECT box, HFONT f, BOOL focused);
void editKey(int id, Edit &e, WPARAM key, BOOL ctrl, BOOL shift);
void editChar(int id, Edit &e, wchar_t ch);
void editClick(int id, Edit &e, int x, int y, BOOL extend);
void editDragTo(int id, Edit &e, int x, int y);
void editSelectWord(int id, Edit &e, int x, int y);
void editWheel(int id, Edit &e, int delta);
void editPaste(int id, Edit &e);
void editBlur(int id, Edit &e);

// 日志选区（拖动选择 / Ctrl+C 或右键复制）
extern BOOL g_logSelecting;
void logSelStart(int x, int y);
void logSelDrag(int x, int y);
void logSelTick(void);                     // 拖选按住不动时由定时器调用：到边缘就持续滚动并延伸选区
void logSelSync(void);                     // 拖选中滚轮滚动后，让选区终点重新跟上鼠标位置
void logSelEnd(void);
void logSelClear(void);
BOOL logHasSel(void);
BOOL logSelCopy(void);
void logFollowTail(void);                  // 清选区 + 恢复自动跟随最新日志
int  logWrapRows(const std::wstring &s);   // 日志按当前宽度折成几行

// 控件
void drawButton(int id, RECT r, const wchar_t *label, int style, BOOL enabled, int icon);
enum { BTN_ACCENT = 0, BTN_GHOST, BTN_DANGER, BTN_ICON };
void drawCheckbox(int id, int x, int y, BOOL *v, const wchar_t *label);
void drawSelect(int id, RECT r, const std::vector<std::wstring> &items, int sel);
void drawChip(RECT r, const wchar_t *label, int state);   // 0 普通 1 成功 2 失败
void drawProgress(RECT track, double pct);
void drawScrollThumb(RECT track, int contentH, int viewH, int offset);

// 热区
extern int g_hover, g_active, g_pressId, g_focusId;
extern int g_rippleId, g_rippleX, g_rippleY, g_rippleMaxR, g_rippleT;
extern BOOL g_dialogAnim;  // 弹窗进入动画中
extern int  g_dlgT;

void uiResetHots(void);
void uiPressStart(int id, int x, int y);
void uiPressEnd(void);
void uiTabFocus(void);
void uiShutdown(void);
void hotAdd(int id, RECT r);
int  hitTest(int x, int y);
BOOL hotRect(int id, RECT *out);
void hoverRepaint(HWND hwnd, int oldId, int newId);

// 页面
void paintAll(HWND hwnd);
void paintPopup(void);
void paintModal(void);
BOOL popupHit(int x, int y, int *outId, int *outIndex);
std::vector<std::wstring> popupItems(void);
RECT modalRect(void);
void modalOpen(int type);

// 后端
enum {
  EV_LOG = 1, EV_PROGRESS, EV_DONE, EV_ALLDONE, EV_STATUS, EV_COOKIE, EV_PREMIUM, EV_LOGREPLACE,
  EV_STATUSTEXT
};
struct Event {
    int type = 0;
    int kind = 0;
    std::wstring text;
    std::wstring label;
    std::wstring extra;
    double pct = 0;
    bool ok = false;
    int total = 0, okCount = 0;
    bool cookieUsed = false;
};
void backendPost(const Event &e);
void backendDrain(void);

void backendInit(HWND hwnd);
void cleanupStaleParts(const std::wstring &dir);
void backendDetect(void);
void backendScanCookies(BOOL userInitiated);
BOOL backendImportCookieFile(const std::wstring &path);
void backendStartJob(void);
void backendStopJob(void);
void backendShutdown(void);

// 文件/进程工具
std::wstring appDir(void);            // video 目录
std::wstring runtimePython(void);      // runtime\python\python.exe
std::wstring ffmpegExe(void);          // tools\...\ffmpeg.exe
std::string  toUtf8(const std::wstring &s);
std::wstring toWide(const std::string &s);
std::wstring pathJoin(const std::wstring &a, const std::wstring &b);
std::wstring dirOf(const std::wstring &p);
void ensureDir(const std::wstring &path);
BOOL pathExists(const std::wstring &p);
std::wstring safeName(const std::wstring &s);
std::wstring readTextFile(const std::wstring &path);

// 设置持久化
void loadAppSettings(void);
void saveAppSettings(void);

extern const wchar_t *QUALITY_NAMES[6];
extern const int THREAD_COUNTS[6];
