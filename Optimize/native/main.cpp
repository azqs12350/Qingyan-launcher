/* ============================================================================
 *  清砚 · 系统优化（原生 C++ 版）
 *  - 界面取自 E:\C++ 的「玻璃拟态设置界面」原型：自写 SDF 光栅器 + 玻璃面板
 *    + 无边框窗口 + 自绘控件，风格与 Settings 原型一致
 *  - 布局沿用 Python 版 Optimize：左上模块勾选、右上参数与状态、
 *    底部执行日志；「一键执行 / 用管理员权限启动」位置不变
 *  - 功能由 native/engine.cpp 实现（注册表 / 服务 / powercfg / netsh / Appx）
 *  编译：build-optimize.cmd（g++）
 * ==========================================================================*/
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <cwchar>
#include <cwctype>
#include <cstdarg>
#include <atomic>
#include <string>
#include <vector>

#include "engine.h"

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

/* ---------------------------------------------------------------- 基础度量 */
static float g_f = 1.0f;
static int   g_scale = 100;
static UINT  g_dpi = 96;
#define PX(v) ((int)((v) * g_f + 0.5f))

#define ARGB(a, r, g, b) \
    ((DWORD)(((DWORD)(BYTE)(a) << 24) | ((DWORD)(BYTE)(r) << 16) | \
             ((DWORD)(BYTE)(g) << 8) | (DWORD)(BYTE)(b)))
#define AHEX(a, hex) ARGB(a, ((hex) >> 16) & 0xFF, ((hex) >> 8) & 0xFF, (hex) & 0xFF)
#define OPQ(hex)     AHEX(255, hex)

static int A_OF(DWORD c) { return (int)((c >> 24) & 0xFF); }
static int R_OF(DWORD c) { return (int)((c >> 16) & 0xFF); }
static int G_OF(DWORD c) { return (int)((c >> 8) & 0xFF); }
static int B_OF(DWORD c) { return (int)(c & 0xFF); }

static DWORD flattenOver(DWORD c, DWORD base)
{
    int a = A_OF(c), ia = 255 - a;
    if (a >= 255) return c;
    return ARGB(255,
                (R_OF(c) * a + R_OF(base) * ia) / 255,
                (G_OF(c) * a + G_OF(base) * ia) / 255,
                (B_OF(c) * a + B_OF(base) * ia) / 255);
}

/* ------------------------------------------------------------------ 主题色 */
struct Theme {
    DWORD text, sub;
    DWORD panelT, panelB, panelEdge;
    DWORD chromeT, chromeB;
    DWORD line, field, hover, knob, groove;
    DWORD bgA, bgB;
    DWORD blob[4];
    DWORD ok, warn, fail;
};

static Theme g_th;
static DWORD g_accent = OPQ(0x3B82F6);     /* E:\C++ 原型的强调色 */

/* -------------------------------------------------------------------- 状态 */
static HWND g_hwndMain = nullptr;
static HANDLE g_mutex = nullptr;      /* 单实例锁；提权重启前要主动释放 */

enum {
    ID_NONE = 0,
    ID_MIN = 20, ID_MAX, ID_CLOSE,
    ID_SEL_ALL = 100, ID_SEL_NONE, ID_RUN, ID_ELEVATE, ID_LOG_CLEAR, ID_RESTART_EXP,
    ID_ITEM_BASE = 200,
    ID_CFG_BASE = 260,
    ID_FIELD_BASE = 280,
    ID_DLG_BASE = 500,
    ID_DLG_OK = 501, ID_DLG_CANCEL = 502,
    ID_DLG_SELALL = 503, ID_DLG_INVERT = 504, ID_DLG_SELNONE = 505,
    ID_DLG_ITEM = 520
};

/* --------------------------------------------------------------- 命中区域 */
#define MAXHOT 320
struct Hot { RECT r; int id; };
static Hot g_hot[MAXHOT];
static int g_hotN, g_hover;
static BOOL g_tracking = FALSE;       /* 已向系统登记过 TME_LEAVE，避免每次移动都重登记 */

/* 交互反馈状态 */
static int g_pressId = 0;
static int g_fadeStep = 0;
static int g_rippleId = 0, g_rippleX = 0, g_rippleY = 0, g_rippleMaxR = 0, g_rippleT = 1000;

/* 自绘八向缩放（窗口已去掉 WS_THICKFRAME，系统不再替我们做边框缩放） */
static int  g_edgeDrag = 0;      /* 位掩码 1=左 2=上 4=右 8=下 */
static int  g_dragX0, g_dragY0;
static RECT g_dragRect0;

static int edgeMask(HWND hwnd, int x, int y)
{
    RECT rc;
    int b = PX(6), m = 0;
    if (IsZoomed(hwnd)) return 0;
    GetClientRect(hwnd, &rc);
    if (x < b) m |= 1;
    else if (x >= rc.right - b) m |= 4;
    if (y < b) m |= 2;
    else if (y >= rc.bottom - b) m |= 8;
    return m;
}

static void hotAdd(int id, RECT r)
{
    if (g_hotN < MAXHOT) { g_hot[g_hotN].id = id; g_hot[g_hotN].r = r; g_hotN++; }
}

static RECT expand(RECT r, int d)
{
    r.left -= d; r.top -= d; r.right += d; r.bottom += d;
    return r;
}

static RECT mkrect(int l, int t, int r, int b)
{
    RECT x;
    x.left = l; x.top = t; x.right = r; x.bottom = b;
    return x;
}

/* --------------------------------------------------------- 帧缓冲 & 光栅器 */
static HDC     g_dc;
static HBITMAP g_bmp, g_bmpOld;
static BYTE   *g_px;
static int     g_w, g_h, g_pitch;

static int g_cl, g_ct, g_cr, g_cb;
static RECT g_pclip;
static BOOL g_resizing;
static BOOL g_inSizeMove;

static RECT rcIsect(RECT a, RECT b)
{
    RECT r;
    r.left = a.left > b.left ? a.left : b.left;
    r.top = a.top > b.top ? a.top : b.top;
    r.right = a.right < b.right ? a.right : b.right;
    r.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
    return r;
}

static void clipApply(RECT r)
{
    HRGN rg;
    r = rcIsect(r, g_pclip);
    rg = CreateRectRgn(r.left, r.top, r.right, r.bottom);
    SelectClipRgn(g_dc, rg);
    DeleteObject(rg);
    if (r.right <= r.left || r.bottom <= r.top) {
        g_cl = 0; g_ct = 0; g_cr = 0; g_cb = 0;
        return;
    }
    g_cl = r.left; g_ct = r.top; g_cr = r.right; g_cb = r.bottom;
}

static void ensureFramebuffer(int w, int h)
{
    if (g_bmp && g_w == w && g_h == h) return;
    if (w <= 0 || h <= 0) return;   /* 最小化等 0 尺寸状态：不创建位图 */
    if (g_bmp) { SelectObject(g_dc, g_bmpOld); DeleteObject(g_bmp); g_bmp = NULL; }

    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    g_bmp = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!g_bmp || !bits) {
        /* 分配失败：清干净状态，绝不能把 NULL 选进 DC 或留下悬空的 g_px */
        if (g_bmp) { DeleteObject(g_bmp); g_bmp = NULL; }
        g_px = nullptr;
        g_bmpOld = NULL;
        g_w = 0; g_h = 0; g_pitch = 0;
        return;
    }
    g_px = (BYTE *)bits;
    g_bmpOld = (HBITMAP)SelectObject(g_dc, g_bmp);
    g_w = w; g_h = h;
    g_pitch = w * 4;
    g_cl = 0; g_ct = 0; g_cr = w; g_cb = h;
}

static inline void blendPx(int x, int y, int r, int g, int b, int a)
{
    BYTE *p;
    int ia;
    if (a <= 0) return;
    if (x < g_cl || y < g_ct || x >= g_cr || y >= g_cb) return;
    if ((unsigned)x >= (unsigned)g_w || (unsigned)y >= (unsigned)g_h) return;
    p = g_px + (size_t)y * g_pitch + (size_t)x * 4;
    if (a >= 255) { p[0] = (BYTE)b; p[1] = (BYTE)g; p[2] = (BYTE)r; return; }
    ia = 255 - a;
    p[0] = (BYTE)((b * a + p[0] * ia) / 255);
    p[1] = (BYTE)((g * a + p[1] * ia) / 255);
    p[2] = (BYTE)((r * a + p[2] * ia) / 255);
}

static float sdRound(float px, float py, float cx, float cy, float hw, float hh, float rad)
{
    float dx = fabsf(px - cx) - (hw - rad);
    float dy = fabsf(py - cy) - (hh - rad);
    float ax = dx > 0 ? dx : 0.0f;
    float ay = dy > 0 ? dy : 0.0f;
    float outside = sqrtf(ax * ax + ay * ay);
    float inside = fminf(fmaxf(dx, dy), 0.0f);
    return outside + inside - rad;
}

static float sdCircle(float px, float py, float cx, float cy, float r)
{
    return sqrtf((px - cx) * (px - cx) + (py - cy) * (py - cy)) - r;
}

static void rectFill(int x, int y, int w, int h, DWORD c)
{
    int i, j, a = A_OF(c);
    int x0 = x, x1 = x + w, y0 = y, y1 = y + h;
    if (a <= 0 || w <= 0 || h <= 0) return;
    if (x0 < g_cl) x0 = g_cl;
    if (y0 < g_ct) y0 = g_ct;
    if (x1 > g_cr) x1 = g_cr;
    if (y1 > g_cb) y1 = g_cb;
    if (x1 <= x0 || y1 <= y0) return;
    for (j = y0; j < y1; j++)
        for (i = x0; i < x1; i++)
            blendPx(i, j, R_OF(c), G_OF(c), B_OF(c), a);
}

static inline void rrEdgePx(int x, int y, float cx, float cy, float hw, float hh, int rad,
                            int r, int g, int b, int a)
{
    float d = sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy, hw, hh, (float)rad);
    float cov = 0.5f - d;
    if (cov <= 0.0f) return;
    if (cov > 1.0f) cov = 1.0f;
    blendPx(x, y, r, g, b, (int)(a * cov));
}

static void rrFill(RECT r, int rad, DWORD cTop, DWORD cBot)
{
    int y, x, y0, y1, x0, x1;
    int midL, midR, midT, midB;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float hw = (r.right - r.left) * 0.5f;
    float hh = (r.bottom - r.top) * 0.5f;
    float span = (float)(r.bottom - r.top);
    if (rad > (int)fminf(hw, hh)) rad = (int)fminf(hw, hh);
    if (rad < 0) rad = 0;

    y0 = r.top > g_ct ? r.top : g_ct;
    y1 = r.bottom < g_cb ? r.bottom : g_cb;
    x0 = r.left > g_cl ? r.left : g_cl;
    x1 = r.right < g_cr ? r.right : g_cr;
    if (y1 <= y0 || x1 <= x0) return;

    midL = r.left + rad + 1;
    midR = r.right - rad - 1;
    midT = r.top + rad + 1;
    midB = r.bottom - rad - 1;

    for (y = y0; y < y1; y++) {
        float t = span > 0 ? (float)(y - r.top) / span : 0.0f;
        int a = (int)(A_OF(cTop) + (A_OF(cBot) - A_OF(cTop)) * t);
        int cr = (int)(R_OF(cTop) + (R_OF(cBot) - R_OF(cTop)) * t);
        int cg = (int)(G_OF(cTop) + (G_OF(cBot) - G_OF(cTop)) * t);
        int cb = (int)(B_OF(cTop) + (B_OF(cBot) - B_OF(cTop)) * t);

        if (y >= midT && y < midB) {
            int xa = x0 > midL ? x0 : midL;
            int xb = x1 < midR ? x1 : midR;
            if (xb < xa) xb = xa;
            for (x = xa; x < xb; x++) blendPx(x, y, cr, cg, cb, a);
            for (x = x0; x < xa; x++) rrEdgePx(x, y, cx, cy, hw, hh, rad, cr, cg, cb, a);
            for (x = xb; x < x1; x++) rrEdgePx(x, y, cx, cy, hw, hh, rad, cr, cg, cb, a);
        } else {
            for (x = x0; x < x1; x++) rrEdgePx(x, y, cx, cy, hw, hh, rad, cr, cg, cb, a);
        }
    }
}

static void rrStroke(RECT r, int rad, int wWidth, DWORD c)
{
    int y, x;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float hw = (r.right - r.left) * 0.5f;
    float hh = (r.bottom - r.top) * 0.5f;
    float half = wWidth * 0.5f;
    int a = A_OF(c);
    int y0, y1;

    y0 = (r.top - wWidth) > g_ct ? (r.top - wWidth) : g_ct;
    y1 = (r.bottom + wWidth) < g_cb ? (r.bottom + wWidth) : g_cb;

    for (y = y0; y < y1; y++) {
        int isTop = (y < r.top + wWidth);
        int isBot = (y >= r.bottom - wWidth);
        int sx0, sx1;
        if (isTop || isBot) {
            sx0 = r.left - wWidth; sx1 = r.right + wWidth;
            sx0 = sx0 > g_cl ? sx0 : g_cl;
            sx1 = sx1 < g_cr ? sx1 : g_cr;
            for (x = sx0; x < sx1; x++) {
                float aa = fabsf(sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy, hw, hh, (float)rad)) - half;
                float cov = 0.5f - aa;
                if (cov <= 0.0f) continue;
                if (cov > 1.0f) cov = 1.0f;
                blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * cov));
            }
        } else {
            int l0 = r.left - wWidth, l1 = r.left + rad + wWidth;
            int r0 = r.right - rad - wWidth, r1 = r.right + wWidth;
            if (l1 >= r0) {
                sx0 = l0; sx1 = r1;
                sx0 = sx0 > g_cl ? sx0 : g_cl;
                sx1 = sx1 < g_cr ? sx1 : g_cr;
                for (x = sx0; x < sx1; x++) {
                    float aa = fabsf(sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy, hw, hh, (float)rad)) - half;
                    float cov = 0.5f - aa;
                    if (cov <= 0.0f) continue;
                    if (cov > 1.0f) cov = 1.0f;
                    blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * cov));
                }
            } else {
                int pass;
                for (pass = 0; pass < 2; pass++) {
                    sx0 = pass == 0 ? l0 : r0;
                    sx1 = pass == 0 ? l1 : r1;
                    sx0 = sx0 > g_cl ? sx0 : g_cl;
                    sx1 = sx1 < g_cr ? sx1 : g_cr;
                    for (x = sx0; x < sx1; x++) {
                        float aa = fabsf(sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy, hw, hh, (float)rad)) - half;
                        float cov = 0.5f - aa;
                        if (cov <= 0.0f) continue;
                        if (cov > 1.0f) cov = 1.0f;
                        blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * cov));
                    }
                }
            }
        }
    }
}

static void rrGlow(RECT r, int rad, int range, DWORD c, int dy)
{
    int y, x;
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float hw = (r.right - r.left) * 0.5f;
    float hh = (r.bottom - r.top) * 0.5f;
    int a = A_OF(c);
    int y0, y1;

    r.top += dy; r.bottom += dy;

    y0 = (r.top - range) > g_ct ? (r.top - range) : g_ct;
    y1 = (r.bottom + range) < g_cb ? (r.bottom + range) : g_cb;

    for (y = y0; y < y1; y++) {
        int outsideV = (y < r.top || y >= r.bottom);
        int l0, l1, r0, r1, single;
        if (outsideV) {
            l0 = r.left - range; l1 = r.right + range; single = 1; r0 = r1 = 0;
        } else {
            l0 = r.left - range;  l1 = r.left + rad + range;
            r0 = r.right - rad - range; r1 = r.right + range;
            single = (l1 >= r0);
        }
        if (single) {
            int sx0 = l0, sx1 = outsideV ? l1 : r1;
            sx0 = sx0 > g_cl ? sx0 : g_cl;
            sx1 = sx1 < g_cr ? sx1 : g_cr;
            for (x = sx0; x < sx1; x++) {
                float d = sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy + dy, hw, hh, (float)rad);
                float k;
                if (d <= 0.0f) continue;
                k = 1.0f - d / (float)range;
                if (k <= 0.0f) continue;
                k = k * k;
                blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * k));
            }
        } else {
            int pass;
            for (pass = 0; pass < 2; pass++) {
                int sx0 = pass == 0 ? l0 : r0, sx1 = pass == 0 ? l1 : r1;
                sx0 = sx0 > g_cl ? sx0 : g_cl;
                sx1 = sx1 < g_cr ? sx1 : g_cr;
                for (x = sx0; x < sx1; x++) {
                    float d = sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy + dy, hw, hh, (float)rad);
                    float k;
                    if (d <= 0.0f) continue;
                    k = 1.0f - d / (float)range;
                    if (k <= 0.0f) continue;
                    k = k * k;
                    blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * k));
                }
            }
        }
    }
}

static void circleFill(int cx, int cy, int d, DWORD c)
{
    int y, x, rr = d / 2, a = A_OF(c);
    int y0, y1, x0, x1;
    if (d <= 0) return;
    y0 = cy - rr - 1 > g_ct ? cy - rr - 1 : g_ct;
    y1 = cy + rr + 2 < g_cb ? cy + rr + 2 : g_cb;
    x0 = cx - rr - 1 > g_cl ? cx - rr - 1 : g_cl;
    x1 = cx + rr + 2 < g_cr ? cx + rr + 2 : g_cr;
    if (y1 <= y0 || x1 <= x0) return;
    for (y = y0; y < y1; y++) {
        for (x = x0; x < x1; x++) {
            float dd = sdCircle((float)x + 0.5f, (float)y + 0.5f, (float)cx, (float)cy, (float)rr);
            float cov = 0.5f - dd;
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * cov));
        }
    }
}

static void circleRing(int cx, int cy, int d, int ww, DWORD c)
{
    int y, x, rr = d / 2, a = A_OF(c);
    int y0, y1, x0, x1;
    y0 = cy - rr - ww > g_ct ? cy - rr - ww : g_ct;
    y1 = cy + rr + ww + 1 < g_cb ? cy + rr + ww + 1 : g_cb;
    x0 = cx - rr - ww > g_cl ? cx - rr - ww : g_cl;
    x1 = cx + rr + ww + 1 < g_cr ? cx + rr + ww + 1 : g_cr;
    if (y1 <= y0 || x1 <= x0) return;
    for (y = y0; y < y1; y++) {
        for (x = x0; x < x1; x++) {
            float dd = fabsf(sdCircle((float)x + 0.5f, (float)y + 0.5f, (float)cx, (float)cy, (float)rr));
            float cov = 0.5f - (dd - ww * 0.5f);
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * cov));
        }
    }
}

static void circleGlow(int cx, int cy, int d, DWORD c)
{
    int y, x, rr = d / 2, a0 = A_OF(c);
    int y0, y1, x0, x1;
    if (d <= 0 || a0 <= 0) return;
    y0 = cy - rr - 1 > g_ct ? cy - rr - 1 : g_ct;
    y1 = cy + rr + 2 < g_cb ? cy + rr + 2 : g_cb;
    x0 = cx - rr - 1 > g_cl ? cx - rr - 1 : g_cl;
    x1 = cx + rr + 2 < g_cr ? cx + rr + 2 : g_cr;
    if (y1 <= y0 || x1 <= x0) return;
    for (y = y0; y < y1; y++) {
        for (x = x0; x < x1; x++) {
            float dd = sdCircle((float)x + 0.5f, (float)y + 0.5f, (float)cx, (float)cy, (float)rr);
            float k = 1.0f - dd / (float)rr;
            if (k <= 0.0f) continue;
            k = k * k;
            blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a0 * k));
        }
    }
}

static void drawRipple(void)
{
    if (g_rippleT >= 1000 || g_rippleMaxR <= 0) return;
    float t = g_rippleT / 1000.0f;
    float ease = 1.0f - (1.0f - t) * (1.0f - t);
    int r = (int)(g_rippleMaxR * ease);
    int a = (int)(110.0f * (1.0f - t));
    if (r <= PX(4) || a <= 0) return;
    circleRing(g_rippleX, g_rippleY, r * 2, PX(2),
               ARGB(a, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
}

static void vGradFill(int x, int y, int w, int h, DWORD cTop, DWORD cBot)
{
    int j, i;
    for (j = 0; j < h; j++) {
        float t = h > 1 ? (float)j / (float)(h - 1) : 0.0f;
        int a = (int)(A_OF(cTop) + (A_OF(cBot) - A_OF(cTop)) * t);
        int cr = (int)(R_OF(cTop) + (R_OF(cBot) - R_OF(cTop)) * t);
        int cg = (int)(G_OF(cTop) + (G_OF(cBot) - G_OF(cTop)) * t);
        int cb = (int)(B_OF(cTop) + (B_OF(cBot) - B_OF(cTop)) * t);
        for (i = 0; i < w; i++)
            blendPx(x + i, y + j, cr, cg, cb, a);
    }
}

static void radialBlob(int cx, int cy, int radius, DWORD c)
{
    int y, x, rr = radius, a0 = A_OF(c);
    int x0 = cx - rr, x1 = cx + rr, y0 = cy - rr, y1 = cy + rr;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g_w) x1 = g_w;
    if (y1 > g_h) y1 = g_h;
    for (y = y0; y < y1; y++) {
        for (x = x0; x < x1; x++) {
            float dx = (float)(x - cx), dy = (float)(y - cy);
            float d = sqrtf(dx * dx + dy * dy) / (float)rr;
            float k;
            if (d >= 1.0f) continue;
            k = 1.0f - d;
            k = k * k * (0.6f + 0.4f * k);
            blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a0 * k));
        }
    }
}

static void noiseOverlay(int alpha)
{
    static unsigned int seed = 20261201u;
    int x, y, step = 2;
    if (alpha <= 0) return;
    for (y = 0; y < g_h; y += step) {
        for (x = 0; x < g_w; x += step) {
            seed = seed * 1103515245u + 12345u;
            if (((seed >> 16) & 3) == 0)
                blendPx(x, y, 255, 255, 255, alpha);
            if (((seed >> 18) & 7) == 0)
                blendPx(x + 1, y + 1, 0, 0, 0, alpha);
        }
    }
}

/* ------------------------------------------------------------- 背景（缓存） */
static HBITMAP g_bgBmp;
static BYTE   *g_bgPx;
static int     g_bgW, g_bgH;
static BOOL    g_bgDirty = TRUE;

static void freeBackground(void)
{
    if (g_bgBmp) { DeleteObject(g_bgBmp); g_bgBmp = NULL; g_bgPx = NULL; }
    g_bgW = g_bgH = 0;
}

static void buildBackground(int w, int h)
{
    HDC dcHalf = NULL;
    HGDIOBJ oldHalf = NULL;
    HBITMAP bmpHalf = NULL;
    BYTE *pxHalf = NULL;
    BITMAPINFO bi;
    int hw, hh, i;

    if (w < 4 || h < 4) return;
    hw = (w + 1) / 2;
    hh = (h + 1) / 2;

    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    dcHalf = CreateCompatibleDC(NULL);
    if (!dcHalf) return;
    bi.bmiHeader.biWidth = hw;
    bi.bmiHeader.biHeight = -hh;
    bmpHalf = CreateDIBSection(dcHalf, &bi, DIB_RGB_COLORS, (void **)&pxHalf, NULL, 0);
    if (!bmpHalf || !pxHalf) {
        if (bmpHalf) DeleteObject(bmpHalf);
        DeleteDC(dcHalf);
        return;
    }
    oldHalf = SelectObject(dcHalf, bmpHalf);

    {
        BYTE *sx = g_px; int sw = g_w, sh = g_h, sp = g_pitch;

        g_px = pxHalf; g_w = hw; g_h = hh; g_pitch = hw * 4;
        g_cl = 0; g_ct = 0; g_cr = hw; g_cb = hh;

        vGradFill(0, 0, hw, hh, g_th.bgA, g_th.bgB);

        {
            int amt = 70, k;
            for (i = 0; i < 4; i++) {
                DWORD c = g_th.blob[i];
                int a = A_OF(c) * amt / 100;
                c = ARGB(a, R_OF(c), G_OF(c), B_OF(c));
                k = (i % 2) ? (int)(hh * 0.55f) : (int)(hw * 0.5f);
                radialBlob((i == 0 || i == 3) ? (int)(hw * 0.18f) : (int)(hw * 0.82f),
                           (i < 2) ? (int)(hh * 0.12f) : (int)(hh * 0.92f),
                           k, c);
            }
            radialBlob(hw / 2, hh / 2, (int)(hw * 0.55f),
                       ARGB(A_OF(g_accent) * amt / 300, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        }

        g_px = sx; g_w = sw; g_h = sh; g_pitch = sp;
        g_cl = 0; g_ct = 0; g_cr = g_w; g_cb = g_h;
    }

    freeBackground();
    {
        HDC dc = CreateCompatibleDC(NULL);
        HGDIOBJ oldFull;
        if (!dc) {
            if (oldHalf) SelectObject(dcHalf, oldHalf);
            DeleteObject(bmpHalf);
            DeleteDC(dcHalf);
            return;
        }
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        g_bgBmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&g_bgPx, NULL, 0);
        if (!g_bgBmp || !g_bgPx) {
            if (g_bgBmp) { DeleteObject(g_bgBmp); g_bgBmp = NULL; }
            g_bgPx = NULL; g_bgW = g_bgH = 0;
            DeleteDC(dc);
            if (oldHalf) SelectObject(dcHalf, oldHalf);
            DeleteObject(bmpHalf);
            DeleteDC(dcHalf);
            return;
        }
        oldFull = SelectObject(dc, g_bgBmp);
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchBlt(dc, 0, 0, w, h, dcHalf, 0, 0, hw, hh, SRCCOPY);
        SelectObject(dc, oldFull);
        DeleteDC(dc);
    }

    {
        BYTE *sx = g_px; int sw = g_w, sh = g_h, sp = g_pitch;

        g_px = g_bgPx; g_w = w; g_h = h; g_pitch = w * 4;
        g_cl = 0; g_ct = 0; g_cr = w; g_cb = h;
        noiseOverlay(10);
        g_px = sx; g_w = sw; g_h = sh; g_pitch = sp;
        g_cl = 0; g_ct = 0; g_cr = g_w; g_cb = g_h;
    }

    if (oldHalf) SelectObject(dcHalf, oldHalf);
    DeleteObject(bmpHalf);
    DeleteDC(dcHalf);
    g_bgW = w; g_bgH = h;
    g_bgDirty = FALSE;
}

/* ------------------------------------------------------------------- 字体 */
static HFONT fBody, fBold, fSmall, fTiny, fPage, fSection, fMono;

static HFONT mkFont(const wchar_t *family, int px, int weight)
{
    return CreateFontW(-PX(px), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, family);
}

static void rebuildFonts(void)
{
    if (fBody) DeleteObject(fBody);
    if (fBold) DeleteObject(fBold);
    if (fSmall) DeleteObject(fSmall);
    if (fTiny) DeleteObject(fTiny);
    if (fPage) DeleteObject(fPage);
    if (fSection) DeleteObject(fSection);
    if (fMono) DeleteObject(fMono);

    fBody    = mkFont(L"Microsoft YaHei UI", 14, FW_NORMAL);
    fBold    = mkFont(L"Microsoft YaHei UI", 14, FW_SEMIBOLD);
    fSmall   = mkFont(L"Microsoft YaHei UI", 12, FW_NORMAL);
    fTiny    = mkFont(L"Microsoft YaHei UI", 11, FW_NORMAL);
    fPage    = mkFont(L"Microsoft YaHei UI", 22, FW_SEMIBOLD);
    fSection = mkFont(L"Microsoft YaHei UI", 12, FW_SEMIBOLD);
    fMono    = mkFont(L"Consolas", 12, FW_NORMAL);
}

/* ------------------------------------------------------------------- 文字 */
static void txt(RECT r, const wchar_t *s, DWORD c, HFONT f, UINT fmt)
{
    HGDIOBJ old = SelectObject(g_dc, f);
    SetTextColor(g_dc, RGB(R_OF(c), G_OF(c), B_OF(c)));
    SetBkMode(g_dc, TRANSPARENT);
    DrawTextW(g_dc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(g_dc, old);
}

static void glassPanel(RECT r, int rad, DWORD topC, DWORD botC, DWORD edge, BOOL shadow, int glowR)
{
    if (shadow) {
        int gr = glowR > 0 ? glowR : PX(18);
        rrGlow(expand(r, 0), rad, gr, ARGB(90, 0, 0, 0), PX(4));
    }
    rrFill(r, rad, topC, botC);
    rrStroke(r, rad, 1, edge);
    {
        RECT t = r;
        t.bottom = r.top + PX(2);
        rrStroke(t, rad, 1, ARGB(46, 255, 255, 255));
    }
}

/* --------------------------------------------------------------- 主题调色板 */
static void computeTheme(void)
{
    g_th.text  = ARGB(255, 240, 243, 248);
    g_th.sub   = ARGB(168, 226, 232, 242);
    g_th.panelT = ARGB(34, 255, 255, 255);
    g_th.panelB = ARGB(14, 255, 255, 255);
    g_th.panelEdge = ARGB(58, 255, 255, 255);
    g_th.chromeT = ARGB(14, 255, 255, 255);
    g_th.chromeB = ARGB(6, 255, 255, 255);
    g_th.line   = ARGB(28, 255, 255, 255);
    g_th.field  = ARGB(30, 255, 255, 255);
    g_th.hover  = ARGB(36, 255, 255, 255);
    g_th.knob   = ARGB(244, 245, 247, 250);
    g_th.groove = ARGB(40, 255, 255, 255);
    g_th.bgA    = ARGB(255, 10, 12, 18);
    g_th.bgB    = ARGB(255, 18, 20, 28);
    g_th.blob[0] = AHEX(120, 0x3B82F6);
    g_th.blob[1] = AHEX(96, 0x8B5CF6);
    g_th.blob[2] = AHEX(80, 0xEC4899);
    g_th.blob[3] = AHEX(72, 0x10B981);
    g_th.ok     = OPQ(0x7EE0A0);
    g_th.warn   = OPQ(0xFFC46B);
    g_th.fail   = OPQ(0xFF9D9D);

    g_th.sub = flattenOver(g_th.sub, ARGB(255, 38, 40, 46));
    g_accent = OPQ(0x3B82F6);
}

/* ------------------------------------------------------------------ 应用状态 */
enum { FLD_DRIVE = 0, FLD_INIT, FLD_MAX, FLD_TARGET, FLD_COUNT };

struct FieldState {
    std::wstring text;
    bool numeric;
    int maxLen;
};

static FieldState g_field[FLD_COUNT];
static int g_focusField = -1;
static RECT g_fieldRect[FLD_COUNT];   /* 各参数下拉框当前屏幕位置（供展开菜单定位） */
static int g_dropField = -1;          /* 当前展开的下拉框（FLD_*），-1 = 未展开 */
static int g_dropHover = -1;          /* 下拉菜单里鼠标悬停的项 */

static bool g_sel[eng::IT_COUNT];
static bool g_bloatSel[eng::BLOAT_COUNT];
static eng::Params g_params;
static bool g_running = false;
static bool g_isAdmin = false;
static HANDLE g_jobThread = nullptr;   /* 执行线程句柄：跑完再关闭，运行期间不允许退出 */

/* ------------------------------------------------------------------- 日志 */
struct LogLine {
    int level;
    std::wstring time;
    std::wstring text;
};

static std::vector<LogLine> g_logs;
static CRITICAL_SECTION g_logCs;
static std::atomic<bool> g_logDirty{true};   /* 执行线程写日志时会置位，必须用原子量避免数据竞争 */
static int g_logScroll = 0;

static std::wstring FmtW(const wchar_t *fmt, ...)
{
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 1024, fmt, ap);
    va_end(ap);
    buf[1023] = 0;
    return std::wstring(buf);
}

static void LogAppend(int level, const std::wstring &text)
{
    LogLine ln;
    SYSTEMTIME st;
    GetLocalTime(&st);
    ln.level = level;
    ln.time = FmtW(L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    ln.text = text;

    EnterCriticalSection(&g_logCs);
    g_logs.push_back(ln);
    if (g_logs.size() > 2000) g_logs.erase(g_logs.begin(), g_logs.begin() + 200);
    LeaveCriticalSection(&g_logCs);

    g_logDirty = true;
    if (g_hwndMain) PostMessageW(g_hwndMain, WM_APP + 1, 0, 0);
}

static void EngineLog(int level, const wchar_t *msg)
{
    LogAppend(level, std::wstring(msg));
}

/* ================================ 一次性装机优化：状态与报告 ================================
   定位是「装好系统后跑一次」：不创建任何开机启动项、不注册计划任务、不常驻。
   跑完留一份报告 + 一个完成标记，下次打开只提示「已完成」，绝不自动重跑。 */

#define REG_KEY L"Software\\QingYan\\Optimize"

static bool g_hasRun = false;
static std::wstring g_lastRunTime;
static int g_lastOk = 0, g_lastTotal = 0;
static std::wstring g_lastReport;
static int g_runOk = 0, g_runTotal = 0;

static bool EnsureDirTree(const std::wstring &dir)
{
    if (dir.empty()) return false;
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); i++) {
        cur += dir[i];
        if (dir[i] == L'\\' || dir[i] == L'/') {
            if (cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
        }
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static std::wstring ReportDir()
{
    wchar_t buf[MAX_PATH] = { 0 };
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH)) return std::wstring();
    return std::wstring(buf) + L"\\QingYan\\Optimize\\reports";
}

static bool WriteTextFileUtf8Bom(const std::wstring &path, const std::wstring &text)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string utf8;
    int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0,
                                   nullptr, nullptr);
    if (need > 0) {
        utf8.resize((size_t)need);
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &utf8[0], need, nullptr,
                            nullptr);
    }
    const char bom[3] = { (char)0xEF, (char)0xBB, (char)0xBF };
    DWORD written = 0;
    WriteFile(h, bom, 3, &written, nullptr);
    if (!utf8.empty()) WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    CloseHandle(h);
    return true;
}

static void LoadRunState()
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    wchar_t buf[MAX_PATH * 2];
    DWORD type = 0, size = sizeof(buf);
    if (RegQueryValueExW(k, L"LastRun", nullptr, &type, (BYTE *)buf, &size) == ERROR_SUCCESS &&
        type == REG_SZ) {
        DWORD chars = size / sizeof(wchar_t);
        if (chars > MAX_PATH * 2) chars = MAX_PATH * 2;
        if (chars == 0) buf[0] = 0;
        else buf[chars - 1] = 0;
        g_lastRunTime = buf;
        g_hasRun = !g_lastRunTime.empty();
    }
    DWORD v = 0, vs = sizeof(v);
    if (RegQueryValueExW(k, L"LastOk", nullptr, &type, (BYTE *)&v, &vs) == ERROR_SUCCESS)
        g_lastOk = (int)v;
    vs = sizeof(v);
    if (RegQueryValueExW(k, L"LastTotal", nullptr, &type, (BYTE *)&v, &vs) == ERROR_SUCCESS)
        g_lastTotal = (int)v;
    size = sizeof(buf);
    if (RegQueryValueExW(k, L"LastReport", nullptr, &type, (BYTE *)buf, &size) == ERROR_SUCCESS &&
        type == REG_SZ) {
        DWORD chars = size / sizeof(wchar_t);
        if (chars > MAX_PATH * 2) chars = MAX_PATH * 2;
        if (chars == 0) buf[0] = 0;
        else buf[chars - 1] = 0;
        g_lastReport = buf;
    }
    RegCloseKey(k);
}

static void SaveRunState(int ok, int total, const std::wstring &report)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::wstring when = FmtW(L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay,
                             st.wHour, st.wMinute);
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL)
        != ERROR_SUCCESS) return;
    RegSetValueExW(k, L"LastRun", 0, REG_SZ, (const BYTE *)when.c_str(),
                   (DWORD)((when.size() + 1) * sizeof(wchar_t)));
    DWORD v = (DWORD)ok;
    RegSetValueExW(k, L"LastOk", 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    v = (DWORD)total;
    RegSetValueExW(k, L"LastTotal", 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    RegSetValueExW(k, L"LastReport", 0, REG_SZ, (const BYTE *)report.c_str(),
                   (DWORD)((report.empty() ? 0 : report.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    g_hasRun = true;
    g_lastRunTime = when;
    g_lastOk = ok;
    g_lastTotal = total;
    g_lastReport = report;
}

static std::wstring TrimW(const std::wstring &s);

/* 这个工具是一次性的：如果历史版本或用户手动把 Optimize 加进了自启，启动时清掉。
   只删「启动命令指向本 exe 本身」的值，不做子串匹配，免得误删 DellOptimize.exe 之类的其他软件。 */
static void ClearSelfAutostart()
{
    wchar_t self[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring selfPath = self;

    const wchar_t *roots[] = {
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Wow6432Node\\Microsoft\\Windows\\CurrentVersion\\Run"
    };
    int removed = 0;
    for (int pass = 0; pass < 2; pass++) {
        HKEY root = pass == 0 ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
        for (size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); r++) {
            HKEY k;
            if (RegOpenKeyExW(root, roots[r], 0, KEY_READ | KEY_SET_VALUE, &k) != ERROR_SUCCESS)
                continue;
            DWORD i = 0;
            for (;;) {
                wchar_t name[256];
                DWORD nameLen = 256;
                BYTE data[2048];
                DWORD dataLen = sizeof(data), type = 0;
                nameLen = 256;
                dataLen = sizeof(data);
                if (RegEnumValueW(k, i, name, &nameLen, nullptr, &type, data, &dataLen)
                    != ERROR_SUCCESS)
                    break;
                if (type != REG_SZ && type != REG_EXPAND_SZ) { i++; continue; }
                wchar_t *val = (wchar_t *)data;
                DWORD chars = dataLen / sizeof(wchar_t);
                val[chars < sizeof(data) / sizeof(wchar_t) ? chars : (sizeof(data) / sizeof(wchar_t)) - 1] = 0;
                std::wstring v = TrimW(val);
                /* 去掉引号与命令行参数，取出 exe 路径 */
                if (!v.empty() && v[0] == L'"') {
                    size_t q = v.find(L'"', 1);
                    v = (q == std::wstring::npos) ? v.substr(1) : v.substr(1, q - 1);
                } else {
                    size_t sp = v.find(L' ');
                    if (sp != std::wstring::npos) v = v.substr(0, sp);
                }
                bool isSelf = !selfPath.empty() &&
                              _wcsicmp(TrimW(v).c_str(), selfPath.c_str()) == 0;
                if (isSelf) {
                    /* 删掉后同索引会顶上来新值，这里原地重查，不要 i++ */
                    RegDeleteValueW(k, name);
                    removed++;
                    continue;
                }
                i++;
            }
            RegCloseKey(k);
        }
    }
    if (removed > 0)
        LogAppend(eng::LV_WARN, FmtW(L"已清理 %d 条指向本工具的开机启动项（本工具设计为一次性运行）",
                                     removed));
}

static void WriteRunReport()
{
    std::wstring dir = ReportDir();
    if (dir.empty() || !EnsureDirTree(dir)) {
        LogAppend(eng::LV_WARN, L"报告目录不可用，本次不生成报告文件");
        SaveRunState(g_runOk, g_runTotal, std::wstring());
        return;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::wstring file = FmtW(L"%s\\optimize-%04d%02d%02d-%02d%02d%02d.txt", dir.c_str(),
                             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::wstring text;
    text += L"清砚 · 系统优化 — 一次性优化报告\r\n";
    text += FmtW(L"时间：%04d-%02d-%02d %02d:%02d:%02d\r\n", st.wYear, st.wMonth, st.wDay,
                 st.wHour, st.wMinute, st.wSecond);
    text += std::wstring(L"权限：") + (g_isAdmin ? L"管理员\r\n" : L"普通用户（部分优化项未生效）\r\n");
    text += FmtW(L"结果：%d/%d 个优化项执行成功\r\n", g_runOk, g_runTotal);
    text += std::wstring(L"说明：本工具只适用于装机后跑一次；本次运行没有创建开机启动项或计划任务，")
            + L"确认结果后可直接删除程序目录。\r\n\r\n";
    text += L"──── 执行日志 ────\r\n";

    EnterCriticalSection(&g_logCs);
    for (size_t i = 0; i < g_logs.size(); i++) {
        const LogLine &ln = g_logs[i];
        const wchar_t *tag = L"  ";
        if (ln.level == eng::LV_OK) tag = L"✔ ";
        else if (ln.level == eng::LV_WARN) tag = L"⚠ ";
        else if (ln.level == eng::LV_FAIL) tag = L"✗ ";
        text += L"[" + ln.time + L"] " + tag + ln.text + L"\r\n";
    }
    LeaveCriticalSection(&g_logCs);

    if (WriteTextFileUtf8Bom(file, text)) {
        LogAppend(eng::LV_OK, L"报告已保存：" + file);
        SaveRunState(g_runOk, g_runTotal, file);
    } else {
        LogAppend(eng::LV_WARN, L"报告写入失败：" + file);
        SaveRunState(g_runOk, g_runTotal, std::wstring());
    }
}


static void InitState()
{
    /* 开关状态 = 系统此刻的真实状态：
       - 普通项（invert=false）：开 = 已处于优化状态
       - 反向项（invert=true） ：开 = 功能本身处于启用状态（如「任务栏聊天」「休眠」「防火墙」）
    逐项读取注册表 / 服务 / 命令行结果判断，不依赖本工具是否记录过 */
    for (int i = 0; i < eng::IT_COUNT; i++) {
        if (!eng::ITEMS[i].group || i == eng::IT_APPS_UNINSTALL || i == eng::IT_LAST_RESTART_EXPLORER) {
            g_sel[i] = false;
            continue;
        }
        bool optimized = eng::DetectItemState(i);
        g_sel[i] = eng::ITEMS[i].invert ? !optimized : optimized;
    }
    for (int i = 0; i < eng::BLOAT_COUNT; i++) g_bloatSel[i] = true;

    g_field[FLD_DRIVE].text = L"D";
    g_field[FLD_DRIVE].numeric = false;
    g_field[FLD_DRIVE].maxLen = 3;

    g_field[FLD_INIT].text = L"4096";
    g_field[FLD_INIT].numeric = true;
    g_field[FLD_INIT].maxLen = 6;

    g_field[FLD_MAX].text = L"8192";
    g_field[FLD_MAX].numeric = true;
    g_field[FLD_MAX].maxLen = 6;

    g_field[FLD_TARGET].text = L"D:\\用户文件夹";
    g_field[FLD_TARGET].numeric = false;
    g_field[FLD_TARGET].maxLen = 200;

    g_isAdmin = eng::IsAdmin();
}

/* ------------------------------------------- 提权状态传递（命令行 --state=） */
static bool g_stateRestored = false;

static std::wstring TrimW(const std::wstring &s)
{
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::wstring HexEncodeW(const std::wstring &s)
{
    static const wchar_t *H = L"0123456789ABCDEF";
    int need = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0,
                                   nullptr, nullptr);
    std::string u8;
    if (need > 0) {
        u8.resize((size_t)need);
        WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &u8[0], need, nullptr, nullptr);
    }
    std::wstring out;
    for (size_t i = 0; i < u8.size(); i++) {
        unsigned char c = (unsigned char)u8[i];
        out.push_back(H[c >> 4]);
        out.push_back(H[c & 15]);
    }
    return out;
}

static std::wstring HexDecodeW(const std::wstring &hex)
{
    auto hv = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return (int)(c - L'0');
        if (c >= L'A' && c <= L'F') return (int)(c - L'A') + 10;
        if (c >= L'a' && c <= L'f') return (int)(c - L'a') + 10;
        return -1;
    };
    std::string u8;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        int a = hv(hex[i]), b = hv(hex[i + 1]);
        if (a < 0 || b < 0) break;
        u8.push_back((char)((a << 4) | b));
    }
    if (u8.empty()) return L"";
    int need = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    if (need <= 0) return L"";
    std::wstring w((size_t)need, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], need);
    return w;
}

/* 把布尔数组编码成十六进制位串：每 4 项 1 个十六进制字符（第 0 项是最低位），去掉高位多余的 0 */
static std::wstring EncodeBits(const bool *sel, int n)
{
    static const wchar_t *H = L"0123456789ABCDEF";
    std::wstring out;
    for (int base = 0; base < n; base += 4) {
        int v = 0;
        for (int b = 0; b < 4 && base + b < n; b++)
            if (sel[base + b]) v |= 1 << b;
        out.push_back(H[v]);
    }
    while (out.size() > 1 && out.back() == L'0') out.pop_back();
    return out;
}

static void DecodeBits(const std::wstring &hex, bool *sel, int n)
{
    for (int i = 0; i < n; i++) sel[i] = false;
    for (size_t k = 0; k < hex.size(); k++) {
        wchar_t c = hex[k];
        int v;
        if (c >= L'0' && c <= L'9') v = (int)(c - L'0');
        else if (c >= L'A' && c <= L'F') v = (int)(c - L'A') + 10;
        else if (c >= L'a' && c <= L'f') v = (int)(c - L'a') + 10;
        else break;
        for (int b = 0; b < 4; b++) {
            int idx = (int)k * 4 + b;
            if (idx < n && (v & (1 << b))) sel[idx] = true;
        }
    }
}

/* 把当前全部开关、预装勾选和参数编码成 --state=ITEMS:BLOAT:DRIVE:INIT:MAX:TARGET */
static std::wstring BuildStateArg(void)
{
    return FmtW(L"--state=%s:%s:%s:%d:%d:%s",
                EncodeBits(g_sel, eng::IT_COUNT).c_str(),
                EncodeBits(g_bloatSel, eng::BLOAT_COUNT).c_str(),
                HexEncodeW(g_field[FLD_DRIVE].text).c_str(),
                _wtoi(g_field[FLD_INIT].text.c_str()),
                _wtoi(g_field[FLD_MAX].text.c_str()),
                HexEncodeW(g_field[FLD_TARGET].text).c_str());
}

static bool ApplyStateArg(const std::wstring &payload)
{
    std::vector<std::wstring> f;
    size_t p = 0;
    for (;;) {
        size_t c = payload.find(L':', p);
        f.push_back(payload.substr(p, c == std::wstring::npos ? std::wstring::npos : c - p));
        if (c == std::wstring::npos) break;
        p = c + 1;
    }
    if (f.size() < 6) return false;
    DecodeBits(f[0], g_sel, eng::IT_COUNT);
    DecodeBits(f[1], g_bloatSel, eng::BLOAT_COUNT);
    std::wstring drv = HexDecodeW(f[2]);
    if (!drv.empty()) g_field[FLD_DRIVE].text = drv.substr(0, (size_t)g_field[FLD_DRIVE].maxLen);
    int init = _wtoi(f[3].c_str()), maxv = _wtoi(f[4].c_str());
    if (init > 0) g_field[FLD_INIT].text = FmtW(L"%d", init);
    if (maxv > 0) g_field[FLD_MAX].text = FmtW(L"%d", maxv);
    std::wstring tgt = HexDecodeW(f[5]);
    if (!tgt.empty()) g_field[FLD_TARGET].text = tgt.substr(0, (size_t)g_field[FLD_TARGET].maxLen);
    return true;
}

/* ------------------------------------------------------------------ 布局 */
struct Layout { RECT mod, param, log; };
static Layout g_lay;

static int chromeHeight(void) { return PX(48); }

static void ComputeLayout(RECT rc)
{
    int pad = PX(14);
    int top = chromeHeight() + PX(10);
    int left = pad, right = rc.right - pad, bottom = rc.bottom - PX(10);
    int gap = PX(14);
    int availW = right - left;
    int availH = bottom - top;
    int lw = (availW - gap) * 3 / 5;
    int topH = (availH - gap) / 2;

    g_lay.mod   = mkrect(left, top, left + lw, top + topH);
    g_lay.param = mkrect(left + lw + gap, top, right, top + topH);
    g_lay.log   = mkrect(left, top + topH + gap, right, bottom);
}

/* ------------------------------------------------------------- 通用控件 */
static void drawGhostButton(RECT r, const wchar_t *label, int id)
{
    if (g_hover == id) rrFill(r, PX(9), g_th.hover, g_th.hover);
    txt(r, label, (g_hover == id) ? g_th.text : g_th.sub, fSmall, DT_CENTER | DT_VCENTER);
    hotAdd(id, r);
}

static void drawAccentButton(RECT r, const wchar_t *label, int id, bool enabled)
{
    DWORD base = enabled ? (g_hover == id ? ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent))
                                          : ARGB(230, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)))
                         : ARGB(60, 255, 255, 255);
    rrFill(r, PX(11), base, ARGB(enabled ? 215 : 60,
                                 R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
    rrStroke(r, PX(11), 1, ARGB(120, 255, 255, 255));
    txt(r, label, enabled ? ARGB(255, 255, 255, 255) : g_th.sub, fSmall,
        DT_CENTER | DT_VCENTER);
    if (enabled) hotAdd(id, r);
}

static void drawCheckbox(int x, int y, bool on, int id)
{
    int d = PX(20);
    RECT r = mkrect(x, y, x + d, y + d);
    if (on) {
        DWORD a = ARGB(235, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        rrFill(r, PX(7), a, ARGB(200, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        rrStroke(r, PX(7), 1, ARGB(130, 255, 255, 255));
        txt(r, L"✓", ARGB(255, 255, 255, 255), fSmall, DT_CENTER | DT_VCENTER);
    } else {
        rrFill(r, PX(7), g_th.field, g_th.field);
        rrStroke(r, PX(7), 1, ARGB(70, 255, 255, 255));
    }
    if (g_hover == id)
        rrStroke(expand(r, PX(3)), PX(9), PX(2), ARGB(90, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
    hotAdd(id, expand(r, PX(6)));
}

/* 参数下拉框：左边显示当前值，右边画一个向下箭头；点击展开选项列表 */
static void drawTextField(RECT r, int idx)
{
    g_fieldRect[idx] = r;
    DWORD edge = (g_dropField == idx)
                     ? ARGB(220, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent))
                     : (g_hover == ID_FIELD_BASE + idx
                            ? ARGB(120, 255, 255, 255) : g_th.line);
    rrFill(r, PX(9), g_th.field, g_th.field);
    rrStroke(r, PX(9), (g_dropField == idx) ? 2 : 1, edge);

    int savedCl = g_cl, savedCt = g_ct, savedCr = g_cr, savedCb = g_cb;
    clipApply(r);

    RECT tx = r;
    tx.left += PX(9);
    tx.right -= PX(20);
    txt(tx, g_field[idx].text.c_str(), g_th.text, fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);

    /* 右侧向下的小箭头 */
    int ax = r.right - PX(12);
    int ay = (r.top + r.bottom) / 2 - PX(2);
    int arm = PX(4);
    for (int i = 0; i < arm; i++) {
        rectFill(ax - arm + i, ay + i, PX(1) + 1, PX(1) + 1, g_th.sub);
        rectFill(ax + arm - i, ay + i, PX(1) + 1, PX(1) + 1, g_th.sub);
    }

    g_cl = savedCl; g_ct = savedCt; g_cr = savedCr; g_cb = savedCb;
    {
        HRGN rg = CreateRectRgn(g_pclip.left, g_pclip.top, g_pclip.right, g_pclip.bottom);
        SelectClipRgn(g_dc, rg);
        DeleteObject(rg);
    }
    hotAdd(ID_FIELD_BASE + idx, r);
}

/* 下拉列表的可选项（固定盘 / 常用页面文件大小 / 迁移目录） */
static std::vector<std::wstring> FieldOptions(int idx)
{
    std::vector<std::wstring> v;
    if (idx == FLD_DRIVE) {
        wchar_t buf[512] = { 0 };
        DWORD n = GetLogicalDriveStringsW(511, buf);
        if (n) {
            for (wchar_t *p = buf; *p; p += wcslen(p) + 1) {
                if (GetDriveTypeW(p) == DRIVE_FIXED)
                    v.push_back(std::wstring(1, (wchar_t)towupper(p[0])));
            }
        }
    } else if (idx == FLD_INIT || idx == FLD_MAX) {
        int init = _wtoi(g_field[FLD_INIT].text.c_str());
        if (init <= 0) init = 4096;
        static const int presets[] = { 512, 1024, 2048, 4096, 8192, 16384,
                                       32768, 65536, 131072, 262144 };
        for (size_t i = 0; i < sizeof(presets) / sizeof(presets[0]); i++) {
            if (idx == FLD_MAX && presets[i] < init) continue;
            v.push_back(std::to_wstring(presets[i]));
        }
    } else if (idx == FLD_TARGET) {
        wchar_t buf[512] = { 0 };
        DWORD n = GetLogicalDriveStringsW(511, buf);
        if (n) {
            for (wchar_t *p = buf; *p; p += wcslen(p) + 1) {
                if (GetDriveTypeW(p) == DRIVE_FIXED)
                    v.push_back(std::wstring(1, (wchar_t)towupper(p[0])) + L":\\用户文件夹");
            }
        }
    }
    /* 当前值不在选项里（比如之前手输或提权传进来的）就放最前面，避免选中项看不到 */
    std::wstring cur = g_field[idx].text;
    if (!cur.empty()) {
        bool found = false;
        for (size_t i = 0; i < v.size(); i++)
            if (v[i] == cur) { found = true; break; }
        if (!found) v.insert(v.begin(), cur);
    }
    return v;
}

/* 计算下拉菜单的位置：默认向下展开，下方空间不够时向上展开 */
static void DropLayout(int field, RECT *list, int *rowH)
{
    std::vector<std::wstring> opts = FieldOptions(field);
    int rh = PX(30);
    RECT fr = g_fieldRect[field];
    int w = fr.right - fr.left;
    if (field == FLD_DRIVE && w < PX(70)) w = PX(70);
    if (field == FLD_INIT || field == FLD_MAX) {
        if (w < PX(96)) w = PX(96);
    }
    int h = (int)opts.size() * rh + PX(8);
    int x = fr.left;
    int y = fr.bottom + PX(4);
    if (y + h > g_h - PX(6) && fr.top - PX(4) - h >= PX(6))
        y = fr.top - PX(4) - h;
    if (x + w > g_w - PX(8)) x = g_w - PX(8) - w;
    if (x < PX(8)) x = PX(8);
    *list = mkrect(x, y, x + w, y + h);
    *rowH = rh;
}

static int DropHitTest(int x, int y, RECT *outList = nullptr, int *outRowH = nullptr)
{
    if (g_dropField < 0) return -1;
    RECT lr;
    int rh = 0;
    DropLayout(g_dropField, &lr, &rh);
    if (outList) *outList = lr;
    if (outRowH) *outRowH = rh;
    if (x < lr.left || x >= lr.right || y < lr.top + PX(4) || y >= lr.bottom - PX(4)) return -1;
    int idx = (y - (lr.top + PX(4))) / rh;
    std::vector<std::wstring> opts = FieldOptions(g_dropField);
    if (idx < 0 || idx >= (int)opts.size()) return -1;
    return idx;
}

static void OpenDrop(int field)
{
    g_dropField = field;
    g_dropHover = -1;
    g_focusField = -1;
    if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
}

static void CloseDrop()
{
    if (g_dropField < 0) return;
    g_dropField = -1;
    g_dropHover = -1;
    if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
}

static void ApplyDropChoice(int field, const std::wstring &val)
{
    if (field < 0 || field >= FLD_COUNT) return;
    g_field[field].text = val;
    if (field == FLD_INIT) {
        /* 初始值调大超过最大值的，最大值自动跟上，避免出现非法区间 */
        int init = _wtoi(g_field[FLD_INIT].text.c_str());
        int maxv = _wtoi(g_field[FLD_MAX].text.c_str());
        if (maxv < init) g_field[FLD_MAX].text = g_field[FLD_INIT].text;
    }
}

/* 下拉菜单绘制：最后画，盖在卡片和按钮上面 */
static void paintDropdown()
{
    if (g_dropField < 0) return;
    std::vector<std::wstring> opts = FieldOptions(g_dropField);
    if (opts.empty()) return;
    RECT lr;
    int rh = 0;
    DropLayout(g_dropField, &lr, &rh);

    /* 阴影 + 面板 */
    rrFill(expand(lr, PX(2)), PX(12), ARGB(70, 0, 0, 0), ARGB(70, 0, 0, 0));
    DWORD bg = ARGB(252, 30, 33, 43);
    rrFill(lr, PX(10), bg, bg);
    rrStroke(lr, PX(10), 1, ARGB(90, 255, 255, 255));

    std::wstring cur = g_field[g_dropField].text;
    for (size_t i = 0; i < opts.size(); i++) {
        RECT row = mkrect(lr.left + PX(4), lr.top + PX(4) + (int)i * rh, lr.right - PX(4),
                          lr.top + PX(4) + (int)(i + 1) * rh);
        bool selected = (opts[i] == cur);
        if ((int)i == g_dropHover) {
            DWORD hv = ARGB(70, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
            rrFill(row, PX(6), hv, hv);
        } else if (selected) {
            DWORD sv = ARGB(40, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
            rrFill(row, PX(6), sv, sv);
        }
        RECT tx = row;
        tx.left += PX(10);
        tx.right -= PX(8);
        txt(tx, opts[i].c_str(), (int)i == g_dropHover ? g_th.text : (selected ? g_th.text : g_th.sub),
            selected ? fBold : fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }
}

static void drawScrollThumb(RECT view, int contentH, int scroll)
{
    int viewH = view.bottom - view.top;
    if (contentH <= viewH + PX(2)) return;
    int trackTop = view.top, trackH = viewH;
    int thumbH = (int)((float)trackH * (float)viewH / (float)contentH);
    int travel = trackH - thumbH;
    int maxScroll = contentH - viewH;
    int thumbY = trackTop + (maxScroll > 0 && travel > 0
                             ? (int)((float)travel * (float)scroll / (float)maxScroll) : 0);
    int bx = view.right - PX(2);
    if (thumbH < PX(36)) thumbH = PX(36);
    if (thumbY < trackTop) thumbY = trackTop;
    if (thumbY + thumbH > trackTop + trackH) thumbY = trackTop + trackH - thumbH;

    RECT tb = mkrect(bx, trackTop, bx + PX(3), trackTop + trackH);
    RECT th = mkrect(bx, thumbY, bx + PX(3), thumbY + thumbH);
    rrFill(tb, PX(2), ARGB(18, 255, 255, 255), ARGB(18, 255, 255, 255));
    rrFill(th, PX(2), ARGB(110, 255, 255, 255), ARGB(110, 255, 255, 255));
}

/* ------------------------------------------------------------------ 标题栏 */
static void paintTitleBar(RECT rc, HWND hwnd)
{
    int h = chromeHeight();
    RECT bar = mkrect(0, 0, rc.right, h);
    int bw = PX(40), bx = rc.right - bw * 3;
    BOOL maxed = IsZoomed(hwnd);

    rrFill(bar, 0, g_th.chromeT, g_th.chromeB);
    rectFill(0, h - 1, rc.right, 1, ARGB(26, 255, 255, 255));

    {
        RECT t = mkrect(PX(18), 0, PX(360), h);
        txt(t, L"清砚 · 系统优化", g_th.text, fBold, DT_LEFT | DT_VCENTER);
    }
    {
        RECT t = mkrect(rc.right - bw * 3 - PX(96), 0, rc.right - bw * 3 - PX(12), h);
        txt(t, L"原生 C++ 版", g_th.sub, fTiny, DT_RIGHT | DT_VCENTER);
    }

    {
        RECT b = mkrect(bx, 0, bx + bw, h);
        if (g_hover == ID_MIN) rrFill(b, 0, g_th.hover, g_th.hover);
        rectFill((b.left + b.right) / 2 - PX(5), h / 2, PX(10), 1, g_th.text);
        hotAdd(ID_MIN, b);
    }
    {
        RECT b = mkrect(bx + bw, 0, bx + bw * 2, h);
        if (g_hover == ID_MAX) rrFill(b, 0, g_th.hover, g_th.hover);
        if (maxed) {
            RECT a = mkrect((b.left + b.right) / 2 - PX(6), h / 2 - PX(5),
                            (b.left + b.right) / 2 + PX(4), h / 2 + PX(5));
            RECT s = mkrect((b.left + b.right) / 2 - PX(4), h / 2 - PX(7),
                            (b.left + b.right) / 2 + PX(6), h / 2 + PX(3));
            rrStroke(a, PX(2), 1, g_th.text);
            rrFill(s, PX(2), ARGB(200, 0, 0, 0), ARGB(200, 0, 0, 0));
            rrStroke(s, PX(2), 1, g_th.text);
        } else {
            RECT a = mkrect((b.left + b.right) / 2 - PX(5), h / 2 - PX(5),
                            (b.left + b.right) / 2 + PX(5), h / 2 + PX(5));
            rrStroke(a, PX(2), 1, g_th.text);
        }
        hotAdd(ID_MAX, b);
    }
    {
        RECT b = mkrect(bx + bw * 2, 0, bx + bw * 3, h);
        DWORD red = AHEX(235, 0xE81123);
        if (g_hover == ID_CLOSE) rrFill(b, 0, red, red);
        {
            DWORD gc = (g_hover == ID_CLOSE) ? ARGB(255, 255, 255, 255) : g_th.text;
            int cx = (b.left + b.right) / 2, cy = h / 2, i, t = PX(6);
            for (i = 0; i <= t; i++) {
                rectFill(cx - t + i, cy - t + i, PX(1) + 1, PX(1) + 1, gc);
                rectFill(cx + t - i, cy - t + i, PX(1) + 1, PX(1) + 1, gc);
                rectFill(cx - t + i, cy + t - i, PX(1) + 1, PX(1) + 1, gc);
                rectFill(cx + t - i, cy + t - i, PX(1) + 1, PX(1) + 1, gc);
            }
        }
        hotAdd(ID_CLOSE, b);
    }
}

/* ------------------------------------------------------------ 优化开关卡片 */
static int g_modScroll = 0;
static int g_modContentH = 0, g_modViewH = 0;

static int ItemRowH(void) { return PX(54); }
static int GroupRowH(void) { return PX(30); }

/* 列表显示项：隐藏组为 nullptr 的项，以及当前系统不适用的项（服务未安装 / Win11 固定合并按钮） */
static bool ItemVisible(int i)
{
    return i >= 0 && i < eng::IT_COUNT && eng::ITEMS[i].group != nullptr && eng::IsItemAvailable(i);
}

static int VisibleItemCount()
{
    int n = 0;
    for (int i = 0; i < eng::IT_COUNT; i++)
        if (ItemVisible(i)) n++;
    return n;
}

/* 按分组归并后的显示顺序：同 group 的项排在一起（例如「显示文件扩展名」归到文件资源管理器组） */
static const std::vector<int> &DisplayOrder()
{
    static std::vector<int> order;
    if (!order.empty()) return order;
    std::vector<std::wstring> groups;
    for (int i = 0; i < eng::IT_COUNT; i++) {
        if (!ItemVisible(i)) continue;
        std::wstring g = eng::ITEMS[i].group;
        bool found = false;
        for (size_t k = 0; k < groups.size(); k++)
            if (groups[k] == g) { found = true; break; }
        if (!found) groups.push_back(g);
    }
    for (size_t k = 0; k < groups.size(); k++) {
        for (int i = 0; i < eng::IT_COUNT; i++) {
            if (!ItemVisible(i)) continue;
            if (groups[k] == eng::ITEMS[i].group) order.push_back(i);
        }
    }
    return order;
}

static int ModuleContentHeight(void)
{
    int h = PX(4);
    const wchar_t *last = nullptr;
    const std::vector<int> &ord = DisplayOrder();
    for (size_t k = 0; k < ord.size(); k++) {
        const eng::ItemDef &it = eng::ITEMS[ord[k]];
        if (k == 0 || wcscmp(it.group, last) != 0) {
            h += GroupRowH();
            last = it.group;
        }
        h += ItemRowH();
    }
    h += PX(6);
    return h;
}

/* 胶囊开关：点一下开、再点一下关；整行可点，开关本身单独登记热区以便优先命中 */
static void drawSwitch(int xRight, int cy, bool on, int id)
{
    int w = PX(40), h = PX(22);
    RECT r = mkrect(xRight - w, cy - h / 2, xRight, cy + h / 2);
    DWORD track = on ? ARGB(235, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent))
                     : ARGB(64, 255, 255, 255);
    rrFill(r, h / 2, track, track);
    rrStroke(r, h / 2, 1, ARGB(on ? 110 : 56, 255, 255, 255));
    int kd = h - PX(4);
    int kx = on ? (r.right - PX(2) - kd) : (r.left + PX(2));
    RECT k = mkrect(kx, r.top + PX(2), kx + kd, r.top + PX(2) + kd);
    DWORD kc = on ? ARGB(255, 255, 255, 255) : ARGB(225, 232, 236, 244);
    if (g_hover == id) kc = ARGB(255, 255, 255, 255);
    circleFill((k.left + k.right) / 2, (k.top + k.bottom) / 2, kd, kc);
    hotAdd(id, expand(r, PX(8)));
}

static void paintModuleCard()
{
    RECT card = g_lay.mod;
    glassPanel(card, PX(16), g_th.panelT, g_th.panelB, g_th.panelEdge, TRUE, 0);

    int enabled = 0;
    for (int i = 0; i < eng::IT_COUNT; i++)
        if (ItemVisible(i) && g_sel[i]) enabled++;

    {
        RECT t = mkrect(card.left + PX(18), card.top + PX(10), card.left + PX(96),
                        card.top + PX(38));
        txt(t, L"优化开关", g_th.text, fBold, DT_LEFT | DT_VCENTER);
    }
    {
        RECT t = mkrect(card.left + PX(90), card.top + PX(12), card.right - PX(16),
                        card.top + PX(38));
        txt(t, FmtW(L"已开启 %d / %d · 拨动开关立即生效", enabled, VisibleItemCount()).c_str(),
            g_th.sub, fSmall, DT_RIGHT | DT_VCENTER | DT_END_ELLIPSIS);
    }

    RECT view = mkrect(card.left + PX(8), card.top + PX(44),
                       card.right - PX(8), card.bottom - PX(12));
    g_modViewH = view.bottom - view.top;
    g_modContentH = ModuleContentHeight();

    int maxScroll = g_modContentH - g_modViewH;
    if (maxScroll < 0) maxScroll = 0;
    if (g_modScroll > maxScroll) g_modScroll = maxScroll;
    if (g_modScroll < 0) g_modScroll = 0;

    {
        int savedCl = g_cl, savedCt = g_ct, savedCr = g_cr, savedCb = g_cb;
        clipApply(view);

        int y = view.top + PX(2) - g_modScroll;
        const wchar_t *lastGroup = nullptr;
        int rowH = ItemRowH();
        const std::vector<int> &ord = DisplayOrder();
        for (size_t k = 0; k < ord.size(); k++) {
            int i = ord[k];
            const eng::ItemDef &it = eng::ITEMS[i];
            if (k == 0 || wcscmp(it.group, lastGroup) != 0) {
                lastGroup = it.group;
                int gh = GroupRowH();
                if (y + gh >= view.top && y <= view.bottom) {
                    RECT gt = mkrect(view.left + PX(14), y + PX(8), view.right - PX(14), y + gh);
                    txt(gt, it.group, g_th.sub, fSection, DT_LEFT | DT_VCENTER);
                }
                y += gh;
            }
            RECT row = mkrect(view.left + PX(2), y, view.right - PX(6), y + rowH);
            y += rowH;
            if (row.bottom < view.top || row.top > view.bottom) continue;

            int rowId = ID_ITEM_BASE + i;
            /* 整行先登记：后面的开关和「配置」按钮盖在行热区上，优先命中 */
            hotAdd(rowId, row);
            if (g_hover == rowId)
                rrFill(expand(row, -PX(2)), PX(10), g_th.hover, g_th.hover);

            int cy = (row.top + row.bottom) / 2;
            int rightText = row.right - PX(14);
            if (it.configurable) {
                RECT cb = mkrect(row.right - PX(12) - PX(58), cy - PX(13),
                                 row.right - PX(12), cy + PX(13));
                rightText = cb.left - PX(10);
                if (g_hover == ID_CFG_BASE + i) {
                    rrFill(cb, PX(8), g_th.hover, g_th.hover);
                    txt(cb, L"配置", g_th.text, fSmall, DT_CENTER | DT_VCENTER);
                } else {
                    DWORD fg = ARGB(45, 255, 255, 255);
                    rrFill(cb, PX(8), fg, fg);
                    rrStroke(cb, PX(8), 1, g_th.line);
                    txt(cb, L"配置", g_th.sub, fSmall, DT_CENTER | DT_VCENTER);
                }
                hotAdd(ID_CFG_BASE + i, cb);
            }
            drawSwitch(rightText, cy, g_sel[i], rowId);
            int tx = row.left + PX(14);
            int tw = rightText - PX(46) - tx;
            if (tw < PX(80)) tw = PX(80);

            RECT t1 = mkrect(tx, row.top + PX(6), tx + tw, row.top + PX(28));
            RECT t2 = mkrect(tx, row.top + PX(26), tx + tw, row.top + PX(48));
            DWORD titleColor = it.adminOnly ? g_th.warn : g_th.text;
            std::wstring title = it.title;
            if (it.adminOnly) title += L"  [需管理员]";
            txt(t1, title.c_str(), titleColor, fBold, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            txt(t2, it.desc, g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);

            rectFill(row.left + PX(14), row.bottom - 1, row.right - row.left - PX(28), 1, g_th.line);
        }

        g_cl = savedCl; g_ct = savedCt; g_cr = savedCr; g_cb = savedCb;
        {
            HRGN rg = CreateRectRgn(g_pclip.left, g_pclip.top, g_pclip.right, g_pclip.bottom);
            SelectClipRgn(g_dc, rg);
            DeleteObject(rg);
        }
    }

    drawScrollThumb(view, g_modContentH, g_modScroll);
}

/* ---------------------------------------------------------- 参数与状态卡片 */
static void paintParamCard()
{
    RECT card = g_lay.param;
    glassPanel(card, PX(16), g_th.panelT, g_th.panelB, g_th.panelEdge, TRUE, 0);

    int x = card.left + PX(16);
    int w = card.right - PX(16) - x;
    int y = card.top + PX(12);

    {
        RECT t = mkrect(x, y, x + w, y + PX(22));
        txt(t, L"参数与状态", g_th.text, fBold, DT_LEFT | DT_VCENTER);
    }
    y += PX(26);

    {
        RECT t = mkrect(x, y, x + w, y + PX(18));
        txt(t, g_isAdmin ? L"✓ 已获取管理员权限" : L"✗ 未获取管理员权限",
            g_isAdmin ? g_th.ok : g_th.warn, fSmall, DT_LEFT | DT_VCENTER);
    }
    y += PX(19);
    if (!g_isAdmin) {
        RECT t = mkrect(x, y, x + w, y + PX(16));
        txt(t, L"（修改 HKLM / sc 需要管理员）", g_th.sub, fTiny, DT_LEFT | DT_VCENTER);
        y += PX(17);
    }

    rectFill(x, y, w, 1, g_th.line);
    y += PX(10);

    {
        RECT t = mkrect(x, y, x + w, y + PX(18));
        txt(t, L"虚拟内存", g_th.sub, fSection, DT_LEFT | DT_VCENTER);
    }
    y += PX(20);

    {
        int fh = PX(28);
        RECT lb = mkrect(x, y, x + PX(34), y + fh);
        txt(lb, L"盘符", g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
        RECT f1 = mkrect(x + PX(38), y, x + PX(38) + PX(48), y + fh);
        drawTextField(f1, FLD_DRIVE);

        RECT lb2 = mkrect(f1.right + PX(18), y, f1.right + PX(18) + PX(56), y + fh);
        txt(lb2, L"初始 MB", g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
        RECT f2 = mkrect(lb2.right + PX(4), y, lb2.right + PX(4) + PX(64), y + fh);
        drawTextField(f2, FLD_INIT);
    }
    y += PX(32);

    {
        int fh = PX(28);
        RECT lb = mkrect(x, y, x + PX(56), y + fh);
        txt(lb, L"最大 MB", g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
        RECT f3 = mkrect(x + PX(60), y, x + PX(60) + PX(64), y + fh);
        drawTextField(f3, FLD_MAX);
    }
    y += PX(34);

    rectFill(x, y, w, 1, g_th.line);
    y += PX(10);

    {
        RECT t = mkrect(x, y, x + w, y + PX(18));
        txt(t, L"用户文件夹迁移", g_th.sub, fSection, DT_LEFT | DT_VCENTER);
    }
    y += PX(20);
    {
        RECT f = mkrect(x, y, x + w, y + PX(30));
        drawTextField(f, FLD_TARGET);
    }

    {
        int runH = PX(36), restartH = PX(30);
        int restartTop = card.bottom - PX(14) - restartH;
        int runTop = restartTop - PX(8) - runH;
        RECT runBtn = mkrect(x, runTop, x + w, runTop + runH);

        /* 原「一键执行」按钮现在只负责把上面填的虚拟内存位置/大小写入系统（单项立即生效） */
        drawAccentButton(runBtn, g_running ? L"执行中…" : L"修改虚拟内存位置",
                         ID_RUN, !g_running);
        if (!g_isAdmin) {
            int gap = PX(8), half = (w - gap) / 2;
            RECT rb = mkrect(x, restartTop, x + half, restartTop + restartH);
            RECT eb = mkrect(x + half + gap, restartTop, x + w, restartTop + restartH);
            drawGhostButton(rb, L"重启资源管理器", ID_RESTART_EXP);
            drawGhostButton(eb, L"管理员权限启动", ID_ELEVATE);
        } else {
            RECT rb = mkrect(x, restartTop, x + w, restartTop + restartH);
            drawGhostButton(rb, L"重启资源管理器", ID_RESTART_EXP);
        }
    }
}

/* --------------------------------------------------------------- 日志卡片 */
static int g_logViewH = 0;

static void paintLogCard()
{
    RECT card = g_lay.log;
    glassPanel(card, PX(16), g_th.panelT, g_th.panelB, g_th.panelEdge, TRUE, 0);

    {
        RECT t = mkrect(card.left + PX(18), card.top + PX(10), card.left + PX(200),
                        card.top + PX(36));
        txt(t, L"执行日志", g_th.text, fBold, DT_LEFT | DT_VCENTER);
    }
    {
        int bw = PX(50), bh = PX(26);
        RECT b = mkrect(card.right - PX(16) - bw, card.top + PX(10),
                        card.right - PX(16), card.top + PX(10) + bh);
        drawGhostButton(b, L"清空", ID_LOG_CLEAR);
    }

    RECT view = mkrect(card.left + PX(14), card.top + PX(44),
                       card.right - PX(14), card.bottom - PX(12));
    int lineH = PX(20);
    g_logViewH = view.bottom - view.top;

    rrFill(view, PX(10), ARGB(210, 9, 11, 16), ARGB(210, 9, 11, 16));
    rrStroke(view, PX(10), 1, g_th.line);

    RECT inner = mkrect(view.left + PX(12), view.top + PX(8),
                        view.right - PX(12), view.bottom - PX(8));
    int innerH = inner.bottom - inner.top;
    if (innerH < lineH) innerH = lineH;

    int total = 0;
    EnterCriticalSection(&g_logCs);
    total = (int)g_logs.size();
    LeaveCriticalSection(&g_logCs);

    int contentH = total * lineH;
    int maxScroll = contentH - innerH;
    if (maxScroll < 0) maxScroll = 0;

    if (g_logDirty) {
        g_logScroll = maxScroll;
        g_logDirty = false;
    }
    if (g_logScroll > maxScroll) g_logScroll = maxScroll;
    if (g_logScroll < 0) g_logScroll = 0;

    {
        int savedCl = g_cl, savedCt = g_ct, savedCr = g_cr, savedCb = g_cb;
        clipApply(inner);

        int first = g_logScroll / lineH;
        int offset = g_logScroll % lineH;
        int y = inner.top - offset;

        EnterCriticalSection(&g_logCs);
        for (size_t i = (size_t)first; i < g_logs.size(); i++) {
            if (y > inner.bottom) break;
            const LogLine &ln = g_logs[i];
            DWORD color = ARGB(255, 216, 219, 227);
            const wchar_t *prefix = L"  ";
            switch (ln.level) {
            case eng::LV_OK:   color = g_th.ok;   prefix = L"✔ "; break;
            case eng::LV_WARN: color = g_th.warn; prefix = L"⚠ "; break;
            case eng::LV_FAIL: color = g_th.fail; prefix = L"✗ "; break;
            default: break;
            }
            std::wstring line = L"[" + ln.time + L"] " + prefix + ln.text;
            RECT r = mkrect(inner.left, y, inner.right, y + lineH);
            txt(r, line.c_str(), color, fMono, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            y += lineH;
        }
        LeaveCriticalSection(&g_logCs);

        g_cl = savedCl; g_ct = savedCt; g_cr = savedCr; g_cb = savedCb;
        {
            HRGN rg = CreateRectRgn(g_pclip.left, g_pclip.top, g_pclip.right, g_pclip.bottom);
            SelectClipRgn(g_dc, rg);
            DeleteObject(rg);
        }
    }

    drawScrollThumb(inner, contentH > 0 ? contentH : lineH, g_logScroll);
}

/* ------------------------------------------------------------------ 弹窗 */
enum { DLG_NONE = 0, DLG_MIGRATE, DLG_UNINSTALL, DLG_BLOAT, DLG_FIREWALL, DLG_DEFENDER };
static int g_dlg = DLG_NONE;
static int g_dlgT = 1000;
static int g_bloatScroll = 0;
static int g_bloatContentH = 0, g_bloatViewH = 0;

static RECT dialogRect(RECT rc)
{
    int w = PX(480), h = PX(300);
    if (g_dlg == DLG_MIGRATE) { w = PX(500); h = PX(470); }
    else if (g_dlg == DLG_UNINSTALL) { w = PX(440); h = PX(330); }
    else if (g_dlg == DLG_FIREWALL || g_dlg == DLG_DEFENDER) { w = PX(560); h = PX(400); }
    else if (g_dlg == DLG_BLOAT) {
        w = PX(560);
        h = PX(640);
        if (h > rc.bottom - PX(40)) h = rc.bottom - PX(40);
    }
    if (w > rc.right - PX(40)) w = rc.right - PX(40);
    return mkrect(rc.right / 2 - w / 2, rc.bottom / 2 - h / 2,
                  rc.right / 2 + w / 2, rc.bottom / 2 + h / 2);
}

static const wchar_t *MIGRATE_BODY[] = {
    L"你开启了「迁移桌面 / 文档 / 下载」开关。",
    L"",
    L"此操作会：",
    L"  1. 用 robocopy 把 C 盘用户文件夹复制到目标路径",
    L"  2. 直接修改 User Shell Folders 注册表",
    L"  3. 重启资源管理器",
    L"",
    L"风险：",
    L"  • 若目标盘有同名旧文件会被跳过（robocopy /XO）",
    L"  • 只改了 User Shell Folders，没改 KnownFolders",
    L"  • OneDrive 用户文件夹绑定可能丢失",
    L"  • 没有自动回滚机制",
    L"",
    L"更安全的方案：右键文件夹 → 属性 → 位置 → 移动",
    L"",
    L"确定还要继续吗？",
};

static const wchar_t *FIREWALL_BODY[] = {
    L"你开启了「关闭 Windows 防火墙」开关。",
    L"",
    L"此操作会：",
    L"  1. 关闭 域 / 专用 / 公用 三个配置文件的 Windows 防火墙",
    L"",
    L"风险：",
    L"  • 本机对外开放的端口不再被拦截，连接公用 Wi-Fi 时风险更高",
    L"  • 仅建议在已由路由器/硬件防火墙隔离的台式机上使用",
    L"",
    L"确定还要继续吗？",
};

static const wchar_t *DEFENDER_BODY[] = {
    L"你开启了「关闭 Microsoft Defender 实时防护」开关。",
    L"",
    L"此操作会：",
    L"  1. 写入策略键，尝试关闭 Microsoft Defender 实时防护",
    L"",
    L"风险：",
    L"  • 关闭后本机将失去实时病毒防护",
    L"  • Win10/11 客户端开启「篡改防护」时，这些策略通常不生效",
    L"  • 仅建议在已安装其他杀毒软件时继续",
    L"",
    L"确定还要继续吗？",
};

static int RowCenterY(RECT row, int d)
{
    return (row.top + row.bottom) / 2 - d / 2;
}

static void paintDialog(RECT rc)
{
    RECT d = dialogRect(rc);
    float te = g_dlgT / 1000.0f;
    te = 1.0f - (1.0f - te) * (1.0f - te);
    int dy = (int)((1.0f - te) * PX(14));
    d.top += dy; d.bottom += dy;

    rectFill(0, 0, rc.right, rc.bottom, ARGB((int)(165 * te), 6, 8, 14));

    rrGlow(d, PX(18), PX(36), ARGB((int)(170 * te), 0, 0, 0), PX(16));
    glassPanel(d, PX(18),
               ARGB((int)(252 * te), 32, 36, 48),
               ARGB((int)(246 * te), 24, 28, 38),
               ARGB((int)(110 * te), 255, 255, 255), TRUE, 0);
    rrStroke(expand(d, -PX(1)), PX(17), 1, ARGB(70, 255, 255, 255));

    int x = d.left + PX(24), w = d.right - PX(24) - x;
    int y = d.top + PX(22);

    if (g_dlg == DLG_MIGRATE) {
        RECT t = mkrect(x, y, x + w, y + PX(30));
        txt(t, L"⚠ 危险操作 · 用户文件夹迁移", g_th.text, fPage, DT_LEFT | DT_VCENTER);
        y += PX(44);
        for (size_t i = 0; i < sizeof(MIGRATE_BODY) / sizeof(MIGRATE_BODY[0]); i++) {
            if (!MIGRATE_BODY[i][0]) { y += PX(6); continue; }
            RECT t2 = mkrect(x, y, x + w, y + PX(22));
            txt(t2, MIGRATE_BODY[i], g_th.sub, fSmall,
                DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            y += PX(22);
        }
    } else if (g_dlg == DLG_FIREWALL || g_dlg == DLG_DEFENDER) {
        size_t cnt = (g_dlg == DLG_FIREWALL)
                         ? sizeof(FIREWALL_BODY) / sizeof(FIREWALL_BODY[0])
                         : sizeof(DEFENDER_BODY) / sizeof(DEFENDER_BODY[0]);
        RECT t = mkrect(x, y, x + w, y + PX(30));
        txt(t, (g_dlg == DLG_FIREWALL) ? L"⚠ 危险操作 · 关闭 Windows 防火墙"
                                       : L"⚠ 高风险 · 关闭 Microsoft Defender",
            g_th.text, fPage, DT_LEFT | DT_VCENTER);
        y += PX(44);
        for (size_t i = 0; i < cnt; i++) {
            const wchar_t *txtLine = (g_dlg == DLG_FIREWALL) ? FIREWALL_BODY[i] : DEFENDER_BODY[i];
            if (!txtLine[0]) { y += PX(6); continue; }
            RECT t2 = mkrect(x, y, x + w, y + PX(22));
            txt(t2, txtLine, g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            y += PX(22);
        }
    } else if (g_dlg == DLG_UNINSTALL) {
        int count = 0;
        for (int i = 0; i < eng::BLOAT_COUNT; i++) if (g_bloatSel[i]) count++;
        RECT t = mkrect(x, y, x + w, y + PX(30));
        txt(t, L"卸载预装推广", g_th.text, fBold, DT_LEFT | DT_VCENTER);
        y += PX(40);
        {
            RECT t2 = mkrect(x, y, x + w, y + PX(22));
            txt(t2, FmtW(L"将卸载 %d 个预装推广应用（Appx + winget）。", count).c_str(),
                g_th.text, fSmall, DT_LEFT | DT_VCENTER);
            y += PX(30);
            txt(mkrect(x, y, x + w, y + PX(22)), L"卸载后无法通过常规「应用和功能」重新安装，",
                g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
            y += PX(22);
            txt(mkrect(x, y, x + w, y + PX(22)), L"需要到 Microsoft Store 或 winget 找回来。",
                g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
            y += PX(22);
            txt(mkrect(x, y, x + w, y + PX(22)), L"注意：新版 Outlook、Xbox 游戏栏等删掉后需自行找回，",
                g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
            y += PX(22);
            txt(mkrect(x, y, x + w, y + PX(22)), L"确认当前用不到再勾选；「全选」会把它们全部勾上。",
                g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
            y += PX(28);
            txt(mkrect(x, y, x + w, y + PX(22)), L"继续？", g_th.text, fSmall,
                DT_LEFT | DT_VCENTER);
        }
    } else if (g_dlg == DLG_BLOAT) {
        RECT t = mkrect(x, y, x + w, y + PX(26));
        txt(t, L"选择要卸载的推广应用", g_th.text, fBold, DT_LEFT | DT_VCENTER);
        y += PX(30);
        {
            RECT t2 = mkrect(x, y, x + w, y + PX(18));
            txt(t2, L"勾选的项会卸载 Appx 包；有 winget ID 的会同时尝试 winget 卸载",
                g_th.sub, fTiny, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
        }
        y += PX(26);

        {
            int bh = PX(26);
            RECT b1 = mkrect(x, y, x + PX(56), y + bh);
            RECT b2 = mkrect(b1.right + PX(8), y, b1.right + PX(8) + PX(56), y + bh);
            RECT b3 = mkrect(b2.right + PX(8), y, b2.right + PX(8) + PX(66), y + bh);
            drawGhostButton(b1, L"全选", ID_DLG_SELALL);
            drawGhostButton(b2, L"反选", ID_DLG_INVERT);
            drawGhostButton(b3, L"全不选", ID_DLG_SELNONE);
        }
        y += PX(34);

        RECT view = mkrect(x, y, x + w, d.bottom - PX(78));
        int rowH = PX(30);
        g_bloatViewH = view.bottom - view.top;
        g_bloatContentH = eng::BLOAT_COUNT * rowH;

        int maxScroll = g_bloatContentH - g_bloatViewH;
        if (maxScroll < 0) maxScroll = 0;
        if (g_bloatScroll > maxScroll) g_bloatScroll = maxScroll;
        if (g_bloatScroll < 0) g_bloatScroll = 0;

        rrFill(view, PX(10), ARGB(140, 8, 10, 16), ARGB(140, 8, 10, 16));
        rrStroke(view, PX(10), 1, g_th.line);

        int savedCl = g_cl, savedCt = g_ct, savedCr = g_cr, savedCb = g_cb;
        clipApply(view);
        for (int i = 0; i < eng::BLOAT_COUNT; i++) {
            RECT row = mkrect(view.left + PX(10), view.top + PX(4) + i * rowH - g_bloatScroll,
                              view.right - PX(10), view.top + PX(4) + i * rowH - g_bloatScroll + rowH);
            if (row.bottom < view.top || row.top > view.bottom) continue;
            int id = ID_DLG_ITEM + i;
            if (g_hover == id) rrFill(expand(row, -PX(2)), PX(8), g_th.hover, g_th.hover);

            int d2 = PX(18);
            RECT cb = mkrect(row.left + PX(6), RowCenterY(row, d2), row.left + PX(6) + d2,
                             RowCenterY(row, d2) + d2);
            if (g_bloatSel[i]) {
                DWORD a = ARGB(235, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
                rrFill(cb, PX(6), a, a);
                txt(cb, L"✓", ARGB(255, 255, 255, 255), fTiny, DT_CENTER | DT_VCENTER);
            } else {
                rrFill(cb, PX(6), g_th.field, g_th.field);
                rrStroke(cb, PX(6), 1, ARGB(70, 255, 255, 255));
            }
            {
                std::wstring name = eng::BLOAT[i].name;
                if (eng::BLOAT[i].winget) name += L"  + winget";
                RECT t2 = mkrect(cb.right + PX(10), row.top, row.right, row.bottom);
                txt(t2, name.c_str(), g_th.text, fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            }
            hotAdd(id, row);
        }
        g_cl = savedCl; g_ct = savedCt; g_cr = savedCr; g_cb = savedCb;
        {
            HRGN rg = CreateRectRgn(g_pclip.left, g_pclip.top, g_pclip.right, g_pclip.bottom);
            SelectClipRgn(g_dc, rg);
            DeleteObject(rg);
        }
        drawScrollThumb(view, g_bloatContentH, g_bloatScroll);
    }

    {
        int bw = PX(84), bh = PX(34);
        int by = d.bottom - PX(16) - bh;
        RECT cancel = mkrect(d.right - PX(24) - bw, by, d.right - PX(24), by + bh);
        RECT ok = mkrect(cancel.left - PX(10) - bw, by, cancel.left - PX(10), by + bh);

        if (g_dlg == DLG_BLOAT) {
            drawGhostButton(cancel, L"取消", ID_DLG_CANCEL);
            drawAccentButton(ok, L"保存", ID_DLG_OK, true);
        } else {
            drawGhostButton(cancel, L"取消", ID_DLG_CANCEL);
            drawAccentButton(ok, L"继续", ID_DLG_OK, true);
        }
    }
}

/* --------------------------------------------------------------- 主画面 */
static void paintWorkspace(RECT rc)
{
    ComputeLayout(rc);
    paintModuleCard();
    paintParamCard();
    paintLogCard();
}

static BOOL hotRect(int id, RECT *out)
{
    for (int i = 0; i < g_hotN; i++)
        if (g_hot[i].id == id) { *out = g_hot[i].r; return TRUE; }
    return FALSE;
}

static void paint(HWND hwnd)
{
    HDC dc;
    PAINTSTRUCT ps;
    RECT rc, full;

    GetClientRect(hwnd, &rc);
    dc = BeginPaint(hwnd, &ps);

    ensureFramebuffer(rc.right, rc.bottom);
    g_hotN = 0;
    computeTheme();

    if (!g_px) {                      /* DIB 分配失败：直接放弃这一帧，避免空指针写入 */
        EndPaint(hwnd, &ps);
        return;
    }

    if (!g_bgPx || g_bgDirty || ((g_bgW != rc.right || g_bgH != rc.bottom) && !g_resizing))
        buildBackground(rc.right, rc.bottom);
    if (!g_bgPx) {
        EndPaint(hwnd, &ps);
        return;
    }

    full = mkrect(0, 0, rc.right, rc.bottom);
    g_pclip = rcIsect(ps.rcPaint, full);
    if (g_pclip.right <= g_pclip.left || g_pclip.bottom <= g_pclip.top) {
        EndPaint(hwnd, &ps);
        return;
    }

    {
        int y, x1, x2, srcW = g_bgW, srcH = g_bgH;
        for (y = g_pclip.top; y < g_pclip.bottom; y++) {
            int sy = y < srcH ? y : srcH - 1;
            BYTE *src = g_bgPx + (size_t)sy * srcW * 4;
            BYTE *dst = g_px + (size_t)y * g_pitch;
            x1 = g_pclip.left; x2 = g_pclip.right;
            if (x1 < srcW) {
                int w = (x2 <= srcW ? x2 : srcW) - x1;
                memcpy(dst + (size_t)x1 * 4, src + (size_t)x1 * 4, (size_t)w * 4);
                x1 += w;
            }
            if (x1 < x2) {
                DWORD c = *(DWORD *)(src + (size_t)(srcW - 1) * 4);
                for (; x1 < x2; x1++) *(DWORD *)(dst + (size_t)x1 * 4) = c;
            }
        }
    }

    clipApply(full);

    paintWorkspace(rc);
    paintTitleBar(rc, hwnd);
    if (g_dlg) paintDialog(rc);
    else if (g_dropField >= 0) paintDropdown();

    if (!g_dlg) {
        if (g_pressId) {
            RECT pr;
            if (hotRect(g_pressId, &pr)) {
                rrFill(pr, PX(8), ARGB(34, 0, 0, 0), ARGB(34, 0, 0, 0));
                hotAdd(g_pressId, pr);
            }
        }
        drawRipple();
    }

    SelectClipRgn(g_dc, NULL);
    g_cl = 0; g_ct = 0; g_cr = g_w; g_cb = g_h;

    BitBlt(dc, g_pclip.left, g_pclip.top, g_pclip.right - g_pclip.left,
           g_pclip.bottom - g_pclip.top, g_dc, g_pclip.left, g_pclip.top, SRCCOPY);
    EndPaint(hwnd, &ps);
}

/* ------------------------------------------------------------------- 输入 */
static int hitTest(int x, int y)
{
    int i;
    /* 倒序扫描：热区是「先画先登记」，后登记的控件盖在上面，命中必须优先给它。
       否则模块行整行热区会挡住同一行里先登记的复选框和「配置」按钮 */
    if (g_dlg) {
        for (i = g_hotN - 1; i >= 0; i--)
            if (g_hot[i].id >= ID_DLG_BASE &&
                x >= g_hot[i].r.left && x < g_hot[i].r.right &&
                y >= g_hot[i].r.top && y < g_hot[i].r.bottom)
                return g_hot[i].id;
        return ID_NONE;
    }
    for (i = g_hotN - 1; i >= 0; i--)
        if (x >= g_hot[i].r.left && x < g_hot[i].r.right &&
            y >= g_hot[i].r.top && y < g_hot[i].r.bottom)
            return g_hot[i].id;
    return ID_NONE;
}

static void hoverRepaint(HWND hwnd, int oldId, int newId)
{
    RECT a, b;
    BOOL ha = oldId ? hotRect(oldId, &a) : FALSE;
    BOOL hb = newId ? hotRect(newId, &b) : FALSE;
    if (ha && hb) {
        RECT u;
        u.left   = (a.left   < b.left)   ? a.left   : b.left;
        u.top    = (a.top    < b.top)    ? a.top    : b.top;
        u.right  = (a.right  > b.right)  ? a.right  : b.right;
        u.bottom = (a.bottom > b.bottom) ? a.bottom : b.bottom;
        u = expand(u, PX(34));
        InvalidateRect(hwnd, &u, FALSE);
    } else if (ha) {
        InvalidateRect(hwnd, &(a = expand(a, PX(34))), FALSE);
    } else if (hb) {
        InvalidateRect(hwnd, &(b = expand(b, PX(34))), FALSE);
    } else {
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

/* ------------------------------------------------------------- 执行与对话框 */
static std::vector<int> SelectedItems()
{
    std::vector<int> items;
    for (int i = 0; i < eng::IT_COUNT; i++)
        if (g_sel[i]) items.push_back(i);
    return items;
}

static bool AnyBloatSelected()
{
    for (int i = 0; i < eng::BLOAT_COUNT; i++)
        if (g_bloatSel[i]) return true;
    return false;
}

/* 只校验「虚拟内存位置/大小」参数（由虚拟内存项开关或右侧「修改虚拟内存位置」按钮触发） */
static bool SyncPagefileParams()
{
    /* 盘符：只接受单个字母，允许带冒号（"D" / "D:"），其余一律报错，不默默截取第一个字符 */
    std::wstring d = TrimW(g_field[FLD_DRIVE].text);
    if (d.empty()) d = L"D";
    if (d.size() == 2 && d[1] == L':') d.resize(1);
    if (d.size() != 1) {
        LogAppend(eng::LV_FAIL, L"参数错误：盘符必须是单个字母 A–Z（例如 D 或 D:）");
        return false;
    }
    wchar_t ch = (wchar_t)towupper(d[0]);
    if (ch < L'A' || ch > L'Z') {
        LogAppend(eng::LV_FAIL, L"参数错误：盘符必须是单个字母 A–Z（例如 D）");
        return false;
    }
    g_field[FLD_DRIVE].text = std::wstring(1, ch);
    g_params.drive = std::wstring(1, ch);

    /* 虚拟内存大小：128–262144 MB，最大 ≥ 初始 */
    int init = _wtoi(g_field[FLD_INIT].text.c_str());
    int maxv = _wtoi(g_field[FLD_MAX].text.c_str());
    if (init <= 0) init = 4096;
    if (maxv <= 0) maxv = 8192;
    if (init < 128 || init > 262144) {
        LogAppend(eng::LV_FAIL, L"参数错误：初始大小需在 128–262144 MB 之间");
        return false;
    }
    if (maxv < init || maxv > 262144) {
        LogAppend(eng::LV_FAIL, L"参数错误：最大大小需 ≥ 初始大小且不超过 262144 MB");
        return false;
    }
    g_params.initMb = init;
    g_params.maxMb = maxv;

    std::wstring root = g_params.drive + L":\\";
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) {
        LogAppend(eng::LV_FAIL, FmtW(L"参数错误：%s 不存在或不是本地固定磁盘，请检查「盘符」",
                                     root.c_str()));
        return false;
    }
    return true;
}

/* 只校验「用户文件夹迁移目标」参数（由迁移项开关触发） */
static bool SyncMigrateParams()
{
    /* 迁移目标目录：必须是绝对路径、不含引号/通配符/百分号、去掉末尾多余反斜杠 */
    std::wstring t = TrimW(g_field[FLD_TARGET].text);
    if (t.empty()) t = L"D:\\用户文件夹";
    for (size_t i = 0; i < t.size(); i++) if (t[i] == L'/') t[i] = L'\\';
    if (t.size() == 2 && iswalpha(t[0]) && t[1] == L':') t += L'\\';
    bool abs = (t.size() >= 3 && iswalpha(t[0]) && t[1] == L':' && t[2] == L'\\') ||
               (t.size() >= 3 && t[0] == L'\\' && t[1] == L'\\');
    if (!abs) {
        LogAppend(eng::LV_FAIL, L"参数错误：迁移目标必须是绝对路径，例如 D:\\用户文件夹");
        return false;
    }
    if (t.find(L'"') != std::wstring::npos) {
        LogAppend(eng::LV_FAIL, L"参数错误：迁移目标路径不能包含引号");
        return false;
    }
    for (size_t i = 0; i < t.size(); i++) {
        wchar_t c = t[i];
        if (c < 32 || c == L'<' || c == L'>' || c == L'|' || c == L'?' || c == L'*' ||
            c == L'%') {
            LogAppend(eng::LV_FAIL, L"参数错误：迁移目标路径不能包含 < > | ? * % 等字符");
            return false;
        }
    }
    while (t.size() > 3 && t.back() == L'\\') t.pop_back();
    g_field[FLD_TARGET].text = t;
    g_params.migrateTarget = t;
    return true;
}

static void SyncBloatSelection()
{
    g_params.bloatSelection.clear();
    for (int i = 0; i < eng::BLOAT_COUNT; i++)
        if (g_bloatSel[i]) g_params.bloatSelection.push_back(i);
}

struct JobCtx {
    int item = -1;
    bool enable = true;
    eng::Params params;
};

/* 当前正在执行的单项任务（供 WM_APP+2 收尾时更新对应开关） */
static int g_jobItem = -1;
static bool g_jobEnable = true;    /* true = 执行优化动作（把功能置为优化状态） */
static bool g_jobDesired = true;   /* 用户期望的开关位置（开=true / 关=false） */
/* 等待确认框的高风险项 */
static int g_pendingItem = -1;

static void StartItemJob(int idx, bool enable, bool desiredOn);
static void OpenDialog(int kind);

static DWORD WINAPI JobThread(LPVOID param)
{
    JobCtx *ctx = (JobCtx *)param;
    int okCount = 0;

    if (ctx->item >= 0 && ctx->item < eng::IT_COUNT) {
        int idx = ctx->item;
        bool r = ctx->enable ? eng::RunItemEnable(idx, ctx->params)
                             : eng::RunItemDisable(idx, ctx->params);
        if (r) okCount = 1;
        LogAppend(r ? eng::LV_OK : eng::LV_FAIL, r ? L"执行结果：成功" : L"执行结果：失败");
    }

    g_runOk = okCount;
    g_runTotal = 1;
    delete ctx;
    if (g_hwndMain) PostMessageW(g_hwndMain, WM_APP + 2, 0, 0);
    return 0;
}

/* 单项立即执行：先校验该项需要填的参数，再在后台线程里执行并把结果写进下方日志
   enable = 是否执行「优化动作」；desiredOn = 用户期望的开关状态（开 / 关） */
static void StartItemJob(int idx, bool enable, bool desiredOn)
{
    if (g_running || idx < 0 || idx >= eng::IT_COUNT) return;

    if (enable) {
        if (idx == eng::IT_MEM_PAGEFILE && !SyncPagefileParams()) {
            g_sel[idx] = !desiredOn;
            if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
            return;
        }
        if (idx == eng::IT_MEM_MIGRATE && !SyncMigrateParams()) {
            g_sel[idx] = !desiredOn;
            if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
            return;
        }
    }
    SyncBloatSelection();

    /* 每次操作只保留本次日志，下面直接就是这一项的测试结果 */
    EnterCriticalSection(&g_logCs);
    g_logs.clear();
    LeaveCriticalSection(&g_logCs);
    g_logScroll = 0;
    g_logDirty = true;
    g_runOk = 0;
    g_runTotal = 1;

    JobCtx *ctx = new JobCtx();
    ctx->item = idx;
    ctx->enable = enable;
    ctx->params = g_params;

    g_running = true;
    g_jobItem = idx;
    g_jobEnable = enable;
    g_jobDesired = desiredOn;
    const wchar_t *act;
    if (enable) act = eng::ITEMS[idx].invert ? L"关闭并立即生效" : L"开启并立即生效";
    else act = eng::ITEMS[idx].invert ? L"恢复开启" : L"关闭并恢复";
    LogAppend(eng::LV_INFO, FmtW(L"──▶ %s（%s）", eng::ITEMS[idx].title, act));

    HANDLE th = CreateThread(nullptr, 0, JobThread, ctx, 0, nullptr);
    if (th) {
        if (g_jobThread) CloseHandle(g_jobThread);
        g_jobThread = th;
    } else {
        delete ctx;
        g_running = false;
        g_jobItem = -1;
        LogAppend(eng::LV_FAIL, L"无法创建执行线程");
    }

    if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
}

/* 拨动某一项的开关：开关显示的是功能本身的开关状态
   - 正向项：开 = 执行优化；关 = 恢复原状
   - 反向项（如「任务栏聊天」「休眠」「防火墙」）：关 = 执行优化把功能关掉；开 = 恢复开启 */
static void ToggleItem(int idx)
{
    if (g_running || idx < 0 || idx >= eng::IT_COUNT) return;

    bool want = !g_sel[idx];
    bool optimize = eng::ITEMS[idx].invert ? !want : want;   /* 是否需要执行优化动作 */
    g_sel[idx] = want;
    if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);

    if (optimize) {
        if (idx == eng::IT_APPS_UNINSTALL && !AnyBloatSelected()) {
            g_sel[idx] = false;
            LogAppend(eng::LV_WARN, L"还没有选择要卸载的应用：请先点该项右侧「配置」勾选应用，再打开开关");
            if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
            return;
        }
        int cfm = eng::ITEMS[idx].confirm;
        if (cfm != eng::CFM_NONE) {
            g_pendingItem = idx;
            int kind = DLG_NONE;
            if (cfm == eng::CFM_MIGRATE) kind = DLG_MIGRATE;
            else if (cfm == eng::CFM_UNINSTALL) kind = DLG_UNINSTALL;
            else if (cfm == eng::CFM_FIREWALL) kind = DLG_FIREWALL;
            else if (cfm == eng::CFM_DEFENDER) kind = DLG_DEFENDER;
            OpenDialog(kind);
            return;
        }
        StartItemJob(idx, true, want);
    } else {
        StartItemJob(idx, false, want);
    }
}

/* 右侧「修改虚拟内存位置」按钮：只控制虚拟内存（页面文件）这一项，不牵扯其它开关 */
static void OnApplyPagefile()
{
    if (g_running) return;
    if (!SyncPagefileParams()) return;
    g_sel[eng::IT_MEM_PAGEFILE] = true;
    StartItemJob(eng::IT_MEM_PAGEFILE, true, true);
    if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
}

/* 右侧「重启资源管理器」按钮：点一下立即重启 explorer.exe */
static void OnRestartExplorerClick()
{
    if (g_running) return;
    StartItemJob(eng::IT_LAST_RESTART_EXPLORER, true, true);
}

static void OpenDialog(int kind)
{
    g_dropField = -1;
    g_dropHover = -1;
    g_dlg = kind;
    g_dlgT = 0;
    g_bloatScroll = 0;
    if (g_hwndMain) {
        SetTimer(g_hwndMain, 5, 16, nullptr);
        InvalidateRect(g_hwndMain, nullptr, FALSE);
    }
}

static void CloseDialog()
{
    g_dlg = DLG_NONE;
    g_dlgT = 1000;
    if (g_hwndMain) {
        KillTimer(g_hwndMain, 5);
        InvalidateRect(g_hwndMain, nullptr, FALSE);
    }
}

static void CancelDialog()
{
    int pending = g_pendingItem;
    g_pendingItem = -1;
    CloseDialog();
    /* 高风险动作是在用户点「确认」后才执行的，取消就把开关拨回原来的位置 */
    if (pending >= 0 && pending < eng::IT_COUNT) {
        g_sel[pending] = !g_sel[pending];
        LogAppend(eng::LV_INFO, FmtW(L"已取消：%s（开关已恢复原状）", eng::ITEMS[pending].title));
        if (g_hwndMain) InvalidateRect(g_hwndMain, nullptr, FALSE);
    }
}

static void OnElevate()
{
    if (g_running) return;
    if (g_isAdmin) return;
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, exe, MAX_PATH);

    /* 把当前勾选和参数编码进 --state= 传给提权后的新实例，避免回到默认值（默认值会带上别的模块） */
    std::wstring args = L"--elevated " + BuildStateArg();

    /* 先让出单实例锁：否则提权后的新进程一启动就看见锁已被占用，
       只会去激活即将关闭的旧窗口，等于什么都没发生 */
    if (g_mutex) {
        ReleaseMutex(g_mutex);
        CloseHandle(g_mutex);
        g_mutex = nullptr;
    }

    HINSTANCE r = ShellExecuteW(nullptr, L"runas", exe, args.c_str(), nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)r > 32) {
        PostMessageW(g_hwndMain, WM_CLOSE, 0, 0);
    } else {
        /* 用户取消了 UAC：锁要拿回来，继续以普通权限运行 */
        g_mutex = CreateMutexW(nullptr, FALSE, L"Local\\QingYanOptimize_Instance");
        if (g_mutex) WaitForSingleObject(g_mutex, 0);
        LogAppend(eng::LV_FAIL, L"提权启动失败（可能取消了 UAC）");
    }
}

static void DialogOk()
{
    int kind = g_dlg;
    CloseDialog();
    if (kind == DLG_BLOAT) {
        int count = 0;
        for (int i = 0; i < eng::BLOAT_COUNT; i++) if (g_bloatSel[i]) count++;
        LogAppend(eng::LV_INFO, FmtW(L"预装推广已配置：%d/%d 项待卸载", count, eng::BLOAT_COUNT));
        return;
    }
    int pending = g_pendingItem;
    g_pendingItem = -1;
    if (pending >= 0 && pending < eng::IT_COUNT) {
        LogAppend(eng::LV_INFO, FmtW(L"已确认：%s", eng::ITEMS[pending].title));
        StartItemJob(pending, true, g_sel[pending]);
    }
}

static void doClick(HWND hwnd, int id)
{
    /* 执行中只允许最小化/最大化/清空日志，其余控件一律不响应 */
    if (g_running && id != ID_MIN && id != ID_MAX && id != ID_LOG_CLEAR) return;
    if (id == ID_CLOSE) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return; }
    if (id == ID_MIN) { ShowWindow(hwnd, SW_MINIMIZE); return; }
    if (id == ID_MAX) {
        ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        return;
    }

    if (id == ID_RUN) {
        OnApplyPagefile();
    } else if (id == ID_RESTART_EXP) {
        OnRestartExplorerClick();
    } else if (id == ID_ELEVATE) {
        OnElevate();
    } else if (id == ID_LOG_CLEAR) {
        EnterCriticalSection(&g_logCs);
        g_logs.clear();
        LeaveCriticalSection(&g_logCs);
        g_logScroll = 0;
        g_logDirty = false;
    } else if (id >= ID_ITEM_BASE && id < ID_ITEM_BASE + eng::IT_COUNT) {
        g_focusField = -1;
        ToggleItem(id - ID_ITEM_BASE);
    } else if (id >= ID_CFG_BASE && id < ID_CFG_BASE + eng::IT_COUNT) {
        int i = id - ID_CFG_BASE;
        if (eng::ITEMS[i].configurable) OpenDialog(DLG_BLOAT);
    } else if (id >= ID_FIELD_BASE && id < ID_FIELD_BASE + FLD_COUNT) {
        g_focusField = id - ID_FIELD_BASE;
    } else if (id == ID_DLG_OK) {
        DialogOk();
        return;
    } else if (id == ID_DLG_CANCEL) {
        CancelDialog();
        return;
    } else if (id == ID_DLG_SELALL) {
        for (int i = 0; i < eng::BLOAT_COUNT; i++) g_bloatSel[i] = true;
    } else if (id == ID_DLG_INVERT) {
        for (int i = 0; i < eng::BLOAT_COUNT; i++) g_bloatSel[i] = !g_bloatSel[i];
    } else if (id == ID_DLG_SELNONE) {
        for (int i = 0; i < eng::BLOAT_COUNT; i++) g_bloatSel[i] = false;
    } else if (id >= ID_DLG_ITEM && id < ID_DLG_ITEM + eng::BLOAT_COUNT) {
        int i = id - ID_DLG_ITEM;
        g_bloatSel[i] = !g_bloatSel[i];
    }

    InvalidateRect(hwnd, NULL, FALSE);
}

/* ------------------------------------------------ 设置持久化 & 窗口位置 */

static int  g_winX, g_winY, g_winW, g_winH;
static BOOL g_hasPlace, g_wasMax;

static BOOL regGetD(HKEY k, const wchar_t *name, int *out)
{
    DWORD v = 0, sz = sizeof(v), type = 0;
    if (RegQueryValueExW(k, name, NULL, &type, (BYTE *)&v, &sz) != ERROR_SUCCESS) return FALSE;
    if (type != REG_DWORD) return FALSE;
    *out = (int)v;
    return TRUE;
}

static void loadSettings()
{
    HKEY k;
    int v;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return;

    if (regGetD(k, L"WX", &v)) { g_winX = v; g_hasPlace = TRUE; }
    if (regGetD(k, L"WY", &v)) g_winY = v;
    if (regGetD(k, L"WW", &v) && v > 320) g_winW = v;
    if (regGetD(k, L"WH", &v) && v > 240) g_winH = v;
    if (regGetD(k, L"Max", &v)) g_wasMax = v ? TRUE : FALSE;
    RegCloseKey(k);
}

static void saveSettings(HWND h)
{
    HKEY k;
    WINDOWPLACEMENT pl;
    DWORD d;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL)
        != ERROR_SUCCESS) return;

    ZeroMemory(&pl, sizeof(pl));
    pl.length = sizeof(pl);
    GetWindowPlacement(h, &pl);

#define SETD(name, val) \
    d = (DWORD)(val); \
    RegSetValueExW(k, name, 0, REG_DWORD, (BYTE *)&d, sizeof(DWORD));

    SETD(L"WX", pl.rcNormalPosition.left);
    SETD(L"WY", pl.rcNormalPosition.top);
    SETD(L"WW", pl.rcNormalPosition.right - pl.rcNormalPosition.left);
    SETD(L"WH", pl.rcNormalPosition.bottom - pl.rcNormalPosition.top);
    SETD(L"Max", pl.showCmd == SW_SHOWMAXIMIZED);

#undef SETD
    RegCloseKey(k);
}

static void placeWindow(HWND h, int w, int ht)
{
    MONITORINFO mi;
    POINT pt;
    RECT wa;
    int x, y;

    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);

    if (g_hasPlace) { pt.x = g_winX + w / 2; pt.y = g_winY + ht / 2; }
    else GetCursorPos(&pt);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    wa = mi.rcWork;

    if (w > wa.right - wa.left) w = wa.right - wa.left;
    if (ht > wa.bottom - wa.top) ht = wa.bottom - wa.top;

    if (g_hasPlace) { x = g_winX; y = g_winY; }
    else {
        x = wa.left + (wa.right - wa.left - w) / 2;
        y = wa.top + (wa.bottom - wa.top - ht) / 2;
    }
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;
    if (x + w > wa.right) x = wa.right - w;
    if (y + ht > wa.bottom) y = wa.bottom - ht;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;

    SetWindowPos(h, NULL, x, y, w, ht, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void dwmAttrs(HWND hwnd)
{
    typedef HRESULT (WINAPI *PFN)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    {
        PFN p = (PFN)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        if (p) {
            int pref = 2;                    /* DWMWA_WINDOW_CORNER_PREFERENCE = ROUND */
            DWORD border = 0xFFFFFFFE;       /* DWMWA_COLOR_NONE：去掉 Win11 的 1px 系统边框 */
            p(hwnd, 33, &pref, sizeof(pref));
            p(hwnd, 34, &border, sizeof(border));
        }
    }
}

static void applyRoundedCorners(HWND hwnd)
{
    /* 1) 去掉 WS_THICKFRAME 顺带带出的 WS_EX_WINDOWEDGE（凸起外框）：WM_NCCALCSIZE
         返回 0 之后它仍会被 DWM 沿窗口四边画成一道浅色细线 */
    {
        LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (ex & WS_EX_WINDOWEDGE) {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_WINDOWEDGE);
            SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
    dwmAttrs(hwnd);
}

static void releaseResources(void)
{
    if (g_bmp) {
        SelectObject(g_dc, g_bmpOld);
        DeleteObject(g_bmp);
        g_bmp = NULL;
    }
    if (g_dc) { DeleteDC(g_dc); g_dc = NULL; }
    if (g_bgBmp) { DeleteObject(g_bgBmp); g_bgBmp = NULL; g_bgPx = NULL; }

    if (fBody)   { DeleteObject(fBody);   fBody = NULL; }
    if (fBold)   { DeleteObject(fBold);   fBold = NULL; }
    if (fSmall)  { DeleteObject(fSmall);  fSmall = NULL; }
    if (fTiny)   { DeleteObject(fTiny);   fTiny = NULL; }
    if (fPage)   { DeleteObject(fPage);   fPage = NULL; }
    if (fSection){ DeleteObject(fSection); fSection = NULL; }
    if (fMono)   { DeleteObject(fMono);   fMono = NULL; }
}

/* --------------------------------------------------------------- 窗口过程 */
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT:
        paint(hwnd);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) return 0;
        if (g_inSizeMove) {
            g_resizing = TRUE;
            SetTimer(hwnd, 1, 140, NULL);
        } else {
            g_resizing = FALSE;
            KillTimer(hwnd, 1);
            g_bgDirty = TRUE;
            /* 最大化/还原会重建非客户区，边框色要重新压一次 */
            if (wp == SIZE_MAXIMIZED || wp == SIZE_RESTORED) dwmAttrs(hwnd);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_TIMER:
        if (wp == 1) {
            if (g_inSizeMove) {
                SetTimer(hwnd, 1, 140, NULL);
                return 0;
            }
            KillTimer(hwnd, 1);
            g_resizing = FALSE;
            g_bgDirty = TRUE;
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == 2) {
            g_fadeStep += 3;
            SetLayeredWindowAttributes(hwnd, 0, (BYTE)(g_fadeStep >= 10 ? 255 : g_fadeStep * 25), LWA_ALPHA);
            if (g_fadeStep >= 10) {
                KillTimer(hwnd, 2);
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
                                  GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~WS_EX_LAYERED);
                SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                applyRoundedCorners(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }
        } else if (wp == 5) {
            g_dlgT += 100;
            if (g_dlgT >= 1000) { g_dlgT = 1000; KillTimer(hwnd, 5); }
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == 8) {
            RECT rr;
            g_rippleT += 100;
            if (g_rippleT >= 1000) { g_rippleT = 1000; KillTimer(hwnd, 8); }
            if (hotRect(g_rippleId, &rr)) {
                rr = expand(rr, PX(20));
                InvalidateRect(hwnd, &rr, FALSE);
            } else {
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_ACTIVATE:
        /* 系统在激活/还原时可能把 WS_EX_WINDOWEDGE 重新挂回来，顺手再压一遍 */
        if (LOWORD(wp) == WA_ACTIVE || LOWORD(wp) == WA_CLICKACTIVE) applyRoundedCorners(hwnd);
        return 0;

    case WM_ENTERSIZEMOVE:
        g_inSizeMove = TRUE;
        g_resizing = TRUE;
        return 0;

    case WM_EXITSIZEMOVE:
        KillTimer(hwnd, 1);
        g_inSizeMove = FALSE;
        g_resizing = FALSE;
        g_bgDirty = TRUE;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        MONITORINFO mi;
        ZeroMemory(&mi, sizeof(mi));
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        mmi->ptMinTrackSize.x = PX(780);
        mmi->ptMinTrackSize.y = PX(620);
        mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
        mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
        mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
        mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
        return 0;
    }

    case WM_NCCALCSIZE:
        return 0;

    case WM_NCHITTEST: {
        POINT pt;
        RECT rc;
        int bw = PX(40);
        pt.x = GET_X_LPARAM(lp);
        pt.y = GET_Y_LPARAM(lp);
        ScreenToClient(hwnd, &pt);
        GetClientRect(hwnd, &rc);

        /* 窗口不再带 WS_THICKFRAME（那是系统 1px 边框的源头），所以：
           - 标题栏（窗钮左侧）返回 HTCAPTION，拖动由系统 SC_MOVE 完成
           - 窗钮与四边一律 HTCLIENT，四边缩放由 WM_LBUTTONDOWN 自绘状态机接管 */
        if (IsZoomed(hwnd)) {
            if (pt.y < chromeHeight() && pt.x < rc.right - bw * 3) return HTCAPTION;
            return HTCLIENT;
        }
        /* 顶部 6px 留给自绘缩放，其余标题栏交给系统拖动 */
        if (pt.y >= PX(6) && pt.y < chromeHeight() && pt.x < rc.right - bw * 3) return HTCAPTION;
        return HTCLIENT;
    }

    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);

        /* 下拉菜单展开时只更新菜单里的悬停项 */
        if (g_dropField >= 0 && !g_dlg && !g_edgeDrag) {
            int h = DropHitTest(x, y);
            if (h != g_dropHover) {
                g_dropHover = h;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        if (g_edgeDrag) {
            RECT r = g_dragRect0;
            int dx = x - g_dragX0, dy = y - g_dragY0;
            int minW = PX(780), minH = PX(620);
            if (g_edgeDrag & 1) {
                r.left += dx;
                if (r.right - r.left < minW) r.left = r.right - minW;
            }
            if (g_edgeDrag & 4) {
                r.right += dx;
                if (r.right - r.left < minW) r.right = r.left + minW;
            }
            if (g_edgeDrag & 2) {
                r.top += dy;
                if (r.bottom - r.top < minH) r.top = r.bottom - minH;
            }
            if (g_edgeDrag & 8) {
                r.bottom += dy;
                if (r.bottom - r.top < minH) r.bottom = r.top + minH;
            }
            SetWindowPos(hwnd, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }

        if (!g_tracking) {
            TRACKMOUSEEVENT t;
            t.cbSize = sizeof(t);
            t.dwFlags = TME_LEAVE;
            t.hwndTrack = hwnd;
            t.dwHoverTime = 0;
            if (TrackMouseEvent(&t)) g_tracking = TRUE;
        }

        {
            int id = hitTest(x, y);
            if (id != g_hover) {
                int old = g_hover;
                g_hover = id;
                hoverRepaint(hwnd, old, id);
            }
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_tracking = FALSE;
        if (g_hover) {
            int old = g_hover;
            g_hover = 0;
            hoverRepaint(hwnd, old, 0);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            int m;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            m = g_edgeDrag ? g_edgeDrag : edgeMask(hwnd, pt.x, pt.y);
            if (m == 3 || m == 12)       SetCursor(LoadCursorW(NULL, IDC_SIZENWSE));
            else if (m == 6 || m == 9)   SetCursor(LoadCursorW(NULL, IDC_SIZENESW));
            else if (m == 1 || m == 5)   SetCursor(LoadCursorW(NULL, IDC_SIZEWE));
            else if (m == 2 || m == 10)  SetCursor(LoadCursorW(NULL, IDC_SIZENS));
            else SetCursor(LoadCursorW(NULL, g_hover ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int id;

        /* 下拉菜单展开时：点选项就选中并收起，点其它地方只收起菜单，不触发底层控件 */
        if (g_dropField >= 0 && !g_dlg) {
            int df = g_dropField;
            int hit = DropHitTest(x, y);
            if (hit >= 0) {
                std::vector<std::wstring> opts = FieldOptions(df);
                if (hit < (int)opts.size()) ApplyDropChoice(df, opts[hit]);
            }
            CloseDrop();
            return 0;
        }

        if (!g_dlg) {
            int m = edgeMask(hwnd, x, y);
            if (m) {
                GetWindowRect(hwnd, &g_dragRect0);
                g_dragX0 = x;
                g_dragY0 = y;
                g_edgeDrag = m;
                g_inSizeMove = TRUE;
                g_resizing = TRUE;
                SetTimer(hwnd, 1, 140, NULL);
                SetCapture(hwnd);
                return 0;
            }
        }

        id = hitTest(x, y);
        if (!id) {
            g_focusField = -1;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        /* 执行中：只放行最小化/最大化/清空日志，其余控件与关窗一律不响应 */
        if (g_running && id != ID_MIN && id != ID_MAX && id != ID_LOG_CLEAR) {
            if (id == ID_CLOSE || id == ID_ELEVATE)
                LogAppend(eng::LV_WARN, L"正在执行中，请等执行完成后再关闭或切换权限");
            return 0;
        }
        /* 窗钮按参考实现「按下即执行」：这里只返回 HTCLIENT，点击靠自己的
           WM_LBUTTONDOWN 处理，所以必须当场动作，不能只挂按压态等 WM_LBUTTONUP */
        if (id == ID_CLOSE) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0; }
        if (id == ID_MIN)   { ShowWindow(hwnd, SW_MINIMIZE); return 0; }
        if (id == ID_MAX)   { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); return 0; }
        if (id >= ID_FIELD_BASE && id < ID_FIELD_BASE + FLD_COUNT) {
            int f = id - ID_FIELD_BASE;
            if (g_dropField == f) CloseDrop();
            else OpenDrop(f);
            return 0;
        }

        g_pressId = id;
        SetCapture(hwnd);
        g_rippleId = id;
        g_rippleX = x; g_rippleY = y;
        {
            RECT pr;
            if (hotRect(id, &pr)) {
                int rw = pr.right - pr.left, rh = pr.bottom - pr.top;
                g_rippleMaxR = (int)(sqrtf((float)rw * rw + (float)rh * rh) / 2) + PX(6);
            } else {
                g_rippleMaxR = PX(40);
            }
        }
        g_rippleT = 0;
        SetTimer(hwnd, 8, 16, NULL);
        doClick(hwnd, id);
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_edgeDrag) {
            g_edgeDrag = 0;
            g_inSizeMove = FALSE;
            g_resizing = FALSE;
            KillTimer(hwnd, 1);
            g_bgDirty = TRUE;
            if (GetCapture() == hwnd) ReleaseCapture();
            g_dragRect0 = mkrect(0, 0, 0, 0);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_pressId) {
            RECT pr;
            int id = g_pressId;
            g_pressId = 0;
            if (hotRect(id, &pr)) {
                pr = expand(pr, PX(34));
                InvalidateRect(hwnd, &pr, FALSE);
            }
        }
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;

    case WM_CAPTURECHANGED:
        if (g_edgeDrag) {
            g_edgeDrag = 0;
            g_inSizeMove = FALSE;
            g_resizing = FALSE;
            KillTimer(hwnd, 1);
            g_bgDirty = TRUE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        if (g_pressId) {
            RECT pr;
            int id = g_pressId;
            g_pressId = 0;
            if (hotRect(id, &pr)) {
                pr = expand(pr, PX(34));
                InvalidateRect(hwnd, &pr, FALSE);
            }
        }
        return 0;

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        POINT pt;
        pt.x = GET_X_LPARAM(lp);
        pt.y = GET_Y_LPARAM(lp);
        ScreenToClient(hwnd, &pt);
        int step = (delta / WHEEL_DELTA) * PX(56);

        if (g_dlg == DLG_BLOAT) {
            int maxScroll = g_bloatContentH - g_bloatViewH;
            if (maxScroll < 0) maxScroll = 0;
            g_bloatScroll -= step;
            if (g_bloatScroll > maxScroll) g_bloatScroll = maxScroll;
            if (g_bloatScroll < 0) g_bloatScroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_dlg) return 0;

        if (PtInRect(&g_lay.mod, pt)) {
            int maxScroll = g_modContentH - g_modViewH;
            if (maxScroll < 0) maxScroll = 0;
            g_modScroll -= step;
            if (g_modScroll > maxScroll) g_modScroll = maxScroll;
            if (g_modScroll < 0) g_modScroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (PtInRect(&g_lay.log, pt)) {
            int total = 0;
            EnterCriticalSection(&g_logCs);
            total = (int)g_logs.size();
            LeaveCriticalSection(&g_logCs);
            int contentH = total * PX(20);
            int maxScroll = contentH - (g_logViewH - PX(16));
            if (maxScroll < 0) maxScroll = 0;
            g_logScroll -= step;
            if (g_logScroll > maxScroll) g_logScroll = maxScroll;
            if (g_logScroll < 0) g_logScroll = 0;
            g_logDirty = false;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        return 0;
    }

    case WM_CHAR: {
        wchar_t ch = (wchar_t)wp;
        if (g_dlg || g_running) return 0;
        if (g_focusField < 0) return 0;
        FieldState &f = g_field[g_focusField];
        if (ch == L'\b') {
            if (!f.text.empty()) f.text.erase(f.text.size() - 1);
        } else if (ch >= 32 && ch != 127) {
            if ((int)f.text.size() < f.maxLen) {
                if (!f.numeric || iswdigit(ch)) f.text.push_back(ch);
            }
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_KEYDOWN:
        if (g_dropField >= 0) {
            if (wp == VK_ESCAPE) CloseDrop();
            return 0;
        }
        if (g_running) {
            if (wp == VK_ESCAPE) { g_focusField = -1; InvalidateRect(hwnd, NULL, FALSE); }
            return 0;
        }
        if (g_dlg) {
            if (wp == VK_ESCAPE) { CancelDialog(); return 0; }
            if (wp == VK_RETURN || wp == VK_SPACE) { DialogOk(); return 0; }
            return 0;
        }
        if (g_focusField >= 0) {
            FieldState &f = g_field[g_focusField];
            if (wp == VK_BACK) {
                if (!f.text.empty()) f.text.erase(f.text.size() - 1);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_TAB) {
                g_focusField = (g_focusField + 1) % FLD_COUNT;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_RETURN || wp == VK_ESCAPE) {
                g_focusField = -1;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        } else if (wp == VK_ESCAPE) {
            g_focusField = -1;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        break;

    case WM_DPICHANGED: {
        RECT *pr = (RECT *)lp;
        g_dpi = HIWORD(wp);
        g_f = (float)g_dpi / 96.0f * (float)g_scale / 100.0f;
        rebuildFonts();
        g_bgDirty = TRUE;
        SetWindowPos(hwnd, NULL, pr->left, pr->top, pr->right - pr->left, pr->bottom - pr->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_APP + 1:
        InvalidateRect(hwnd, &g_lay.log, FALSE);
        return 0;

    case WM_APP + 2: {
        g_running = false;
        if (g_jobThread) { CloseHandle(g_jobThread); g_jobThread = nullptr; }
        int i = g_jobItem;
        bool desired = g_jobDesired;
        g_jobItem = -1;
        bool ok = g_runOk > 0;
        if (i >= 0 && i < eng::IT_COUNT) {
            if (i == eng::IT_LAST_RESTART_EXPLORER) {
                g_sel[i] = false;       /* 右侧按钮触发的一次性动作，不占开关 */
                LogAppend(ok ? eng::LV_OK : eng::LV_FAIL,
                          ok ? L"资源管理器已重启" : L"重启资源管理器失败，请重新登录后再试");
            } else {
                g_sel[i] = ok ? desired : !desired;   /* 失败：开关自动弹回原状态 */
                if (ok) {
                    LogAppend(eng::LV_OK, FmtW(L"%s：已%s并生效", eng::ITEMS[i].title,
                                               desired ? L"打开" : L"关闭"));
                    /* 只有需要重启资源管理器才提示，不需要的项不输出这条日志 */
                    if (eng::ITEMS[i].needExplorerRestart)
                        LogAppend(eng::LV_INFO,
                                  L"提示：需要重启资源管理器后生效，可点右侧「重启资源管理器」");
                } else {
                    LogAppend(eng::LV_FAIL,
                              FmtW(L"%s：执行失败，开关已恢复到原状态", eng::ITEMS[i].title));
                }
            }
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_CLOSE:
        if (g_running) {
            LogAppend(eng::LV_WARN, L"正在执行中，请等执行完成后再关闭");
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        saveSettings(hwnd);
        break;

    case WM_DESTROY:
        if (g_jobThread) { CloseHandle(g_jobThread); g_jobThread = nullptr; }
        releaseResources();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------- 入口 */
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmd, int nShow)
{
    WNDCLASSEXW wc;
    HWND hwnd;
    MSG msg;
    (void)hPrev;
    (void)cmd;

    {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        typedef BOOL (WINAPI *PFN_CTX)(HANDLE);
        typedef BOOL (WINAPI *PFN_AWARE)(void);
        PFN_CTX pctx = (PFN_CTX)(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext");
        if (pctx) {
            pctx((HANDLE)(LONG_PTR)-4);
        } else {
            PFN_AWARE pold = (PFN_AWARE)(void *)GetProcAddress(u, "SetProcessDPIAware");
            if (pold) pold();
        }
    }
    {
        HDC sdc = GetDC(NULL);
        g_dpi = GetDeviceCaps(sdc, LOGPIXELSX);
        ReleaseDC(NULL, sdc);
    }

    InitializeCriticalSection(&g_logCs);
    loadSettings();
    LoadRunState();
    g_f = (float)g_dpi / 96.0f * (float)g_scale / 100.0f;
    rebuildFonts();
    computeTheme();
    InitState();
    /* 由「用管理员权限启动」拉起的实例：还原提权前的模块勾选、预装勾选和参数 */
    {
        const wchar_t *cl = GetCommandLineW();
        const wchar_t *st = wcsstr(cl, L"--state=");
        if (st) {
            std::wstring payload = st + 8;
            size_t sp = payload.find_first_of(L" \t\r\n");
            if (sp != std::wstring::npos) payload.resize(sp);
            g_stateRestored = ApplyStateArg(payload);
        }
    }
    eng::SetLogger(EngineLog);

    g_dc = CreateCompatibleDC(NULL);
    if (!g_dc) return 1;

    {
        /* --elevated：由「用管理员权限启动」拉起的替代实例，允许等旧实例退出后再接管 */
        BOOL elevated = wcsstr(GetCommandLineW(), L"--elevated") != nullptr;
        DWORD waitMs = elevated ? 3000 : 0;

        g_mutex = CreateMutexW(NULL, FALSE, L"Local\\QingYanOptimize_Instance");
        if (g_mutex && WaitForSingleObject(g_mutex, waitMs) == WAIT_TIMEOUT) {
            HWND old = FindWindowW(L"QingYanOptimizeWnd", NULL);
            if (old) {
                if (IsIconic(old)) ShowWindow(old, SW_RESTORE);
                SetForegroundWindow(old);
            }
            return 0;
        }
        if (!g_mutex) {
            /* 拿不到锁句柄就退化成多实例，至少不阻塞启动 */
        }
    }

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"QingYanOptimizeWnd";
    RegisterClassExW(&wc);

    hwnd = CreateWindowExW(0, wc.lpszClassName, L"清砚 · 系统优化",
                           /* 不带 WS_THICKFRAME：它是系统在无边框窗口上继续画 1px 浅色
                              边框的根源。缩放改由 WM_LBUTTONDOWN 的自绘状态机实现 */
                           WS_POPUP | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
                           0, 0, g_winW > 0 ? g_winW : PX(880),
                           g_winH > 0 ? g_winH : PX(720),
                           NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;

    g_hwndMain = hwnd;
    applyRoundedCorners(hwnd);
    {   /* 先算一遍布局，保证首帧之前滚轮/命中判断就有正确的矩形 */
        RECT rc;
        GetClientRect(hwnd, &rc);
        ComputeLayout(rc);
    }

    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);

    placeWindow(hwnd, g_winW > 0 ? g_winW : PX(880), g_winH > 0 ? g_winH : PX(720));

    ShowWindow(hwnd, g_wasMax ? SW_SHOWMAXIMIZED : (nShow > 0 ? nShow : SW_SHOW));
    UpdateWindow(hwnd);
    SetTimer(hwnd, 2, 16, NULL);

    LogAppend(eng::LV_INFO, L"系统优化已就绪（原生 C++ 版）");
    if (g_stateRestored)
        LogAppend(eng::LV_INFO, L"已沿用提权前窗口的开关状态与参数");
    /* 启动时已按系统当前真实状态显示各开关，这里只做说明，不再自动执行任何修改 */
    LogAppend(eng::LV_INFO,
              L"上方开关显示对应功能此刻的真实状态：开 = 功能启用，关 = 功能关闭；"
              L"拨动开关立即生效，无需批量执行");
    ClearSelfAutostart();
    LogAppend(g_isAdmin ? eng::LV_OK : eng::LV_WARN,
              g_isAdmin ? L"已获取管理员权限，HKLM / 服务相关的优化项可正常执行"
                        : L"未获取管理员权限，HKLM / 服务相关的优化项会失败，可点「用管理员权限启动」"
                          L"（请在 UAC 窗口用当前账户提权，输入其他管理员账号会把用户设置改到那个账户）");

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

