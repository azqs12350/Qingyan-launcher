// 自写 SDF 光栅器 + 玻璃拟态基底（源自 E:\C++\main.c，改为 C++ 与夜幕配色）
#include "app.h"

float g_f = 1.0f;
int   g_scale = 100;
UINT  g_dpi = 96;

Theme g_th;
DWORD g_accent = AHEX(255, 0xA8BAFF);
DWORD g_accentBase = AHEX(255, 0xA8BAFF);
const DWORD PLATFORM_COLORS[5] = {
    AHEX(255, 0xFF7AA2),   // B站
    AHEX(255, 0x25F4EE),   // 抖音
    AHEX(255, 0xFF6A00),   // 快手
    AHEX(255, 0xFE2C55),   // 小红书
    AHEX(255, 0x00E5A0),   // 网页抓取
};

HDC   g_dc = NULL;
BYTE *g_px = NULL;
int   g_w = 0, g_h = 0, g_pitch = 0;
int   g_cl = 0, g_ct = 0, g_cr = 0, g_cb = 0;
RECT  g_pclip = {0, 0, 0, 0};

static HBITMAP g_bmp = NULL;
static HGDIOBJ g_bmpOld = NULL;

BYTE *g_bgPx = NULL;
int   g_bgW = 0, g_bgH = 0;
BOOL  g_bgDirty = TRUE;
static HBITMAP g_bgBmp = NULL;

HFONT fBody, fBold, fSmall, fTiny, fPage, fSection, fMono, fMonoSm, fChip, fBtn;

DWORD flattenOver(DWORD c, DWORD base)
{
    int a = A_OF(c), ia = 255 - a;
    if (a >= 255) return c;
    return ARGB(255,
                (R_OF(c) * a + R_OF(base) * ia) / 255,
                (G_OF(c) * a + G_OF(base) * ia) / 255,
                (B_OF(c) * a + B_OF(base) * ia) / 255);
}

void computeTheme(void)
{
    g_th.text      = ARGB(255, 240, 243, 248);
    g_th.sub       = ARGB(158, 226, 232, 242);
    g_th.faint     = ARGB(112, 226, 232, 242);
    g_th.panelT    = ARGB(13, 255, 255, 255);
    g_th.panelB    = ARGB(3, 255, 255, 255);
    g_th.panelEdge = ARGB(20, 255, 255, 255);
    g_th.chromeT   = ARGB(8, 255, 255, 255);
    g_th.chromeB   = ARGB(3, 255, 255, 255);
    g_th.line      = ARGB(20, 255, 255, 255);
    g_th.field     = ARGB(72, 0, 0, 0);
    g_th.fieldEdge = ARGB(22, 255, 255, 255);
    g_th.fieldText = ARGB(238, 240, 243, 248);
    g_th.hover     = ARGB(22, 255, 255, 255);
    g_th.knob      = ARGB(246, 248, 249, 252);
    g_th.groove    = ARGB(38, 255, 255, 255);
    g_th.bgA       = ARGB(255, 31, 33, 42);
    g_th.bgB       = ARGB(255, 14, 15, 20);
    g_th.blob[0]   = AHEX(66, 0x7A94FF);
    g_th.blob[1]   = AHEX(42, 0xFF96C6);
    g_th.blob[2]   = AHEX(52, 0x5E7AFF);
    g_th.blob[3]   = AHEX(30, 0xA8BAFF);

    /* GDI 文字不吃 alpha：把次级文字的透明度压到面板叠背景的等效底色上 */
    DWORD base = ARGB(255, 30, 32, 41);
    g_th.sub   = flattenOver(g_th.sub, base);
    g_th.faint = flattenOver(g_th.faint, base);
    g_th.fieldText = flattenOver(g_th.fieldText, base);
}

RECT rcIsect(RECT a, RECT b)
{
    RECT r;
    r.left   = a.left   > b.left   ? a.left   : b.left;
    r.top    = a.top    > b.top    ? a.top    : b.top;
    r.right  = a.right  < b.right  ? a.right  : b.right;
    r.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
    return r;
}

void clipApply(RECT r)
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

void clipReset(void)
{
    SelectClipRgn(g_dc, NULL);
    g_cl = 0; g_ct = 0; g_cr = g_w; g_cb = g_h;
}

void ensureFramebuffer(int w, int h)
{
    if (g_bmp && g_w == w && g_h == h) return;
    if (g_bmp) { SelectObject(g_dc, g_bmpOld); DeleteObject(g_bmp); g_bmp = NULL; }

    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    g_bmp = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, (void **)&g_px, NULL, 0);
    g_bmpOld = SelectObject(g_dc, g_bmp);
    g_w = w; g_h = h;
    g_pitch = w * 4;
    g_cl = 0; g_ct = 0; g_cr = w; g_cb = h;
}

void blendPx(int x, int y, int r, int g, int b, int a)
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

void rectFill(int x, int y, int w, int h, DWORD c)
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

static void rrEdgePx(int x, int y, float cx, float cy, float hw, float hh, int rad,
                     int r, int g, int b, int a)
{
    float d = sdRound((float)x + 0.5f, (float)y + 0.5f, cx, cy, hw, hh, (float)rad);
    float cov = 0.5f - d;
    if (cov <= 0.0f) return;
    if (cov > 1.0f) cov = 1.0f;
    blendPx(x, y, r, g, b, (int)(a * cov));
}

void rrFill(RECT r, int rad, DWORD cTop, DWORD cBot)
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

void rrStroke(RECT r, int rad, int wWidth, DWORD c)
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
            int l0 = r.left - wWidth,          l1 = r.left + rad + wWidth;
            int r0 = r.right - rad - wWidth,   r1 = r.right + wWidth;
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

void rrGlow(RECT r, int rad, int range, DWORD c, int dy)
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

void circleFill(int cx, int cy, int d, DWORD c)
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

void circleRing(int cx, int cy, int d, int ww, DWORD c)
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

void circleGlow(int cx, int cy, int d, DWORD c)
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
            float dd = sdCircle((float)x + 0.5f, (float)y + 0.5f,
                                (float)cx, (float)cy, (float)rr);
            float k = 1.0f - dd / (float)rr;
            if (k <= 0.0f) continue;
            k = k * k;
            blendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a0 * k));
        }
    }
}

void vGradFill(int x, int y, int w, int h, DWORD cTop, DWORD cBot)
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

void radialBlob(int cx, int cy, int radius, DWORD c)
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

void noiseOverlay(int alpha)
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

void freeBackground(void)
{
    if (g_bgBmp) { DeleteObject(g_bgBmp); g_bgBmp = NULL; g_bgPx = NULL; }
    g_bgW = g_bgH = 0;
}

void buildBackground(int w, int h)
{
    HDC dcHalf = NULL;
    HGDIOBJ oldHalf = NULL;
    HBITMAP bmpHalf = NULL;
    BYTE *pxHalf = NULL;
    BITMAPINFO bi;
    int hw, hh;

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

        /* 三块彩色光斑：左上偏蓝、右上偏粉、下方偏靛（对应 styles.css 的三层径向光） */
        radialBlob((int)(hw * 0.10f), (int)(hh * -0.05f), (int)(hw * 0.95f), g_th.blob[0]);
        radialBlob((int)(hw * 1.00f), (int)(hh * -0.02f), (int)(hw * 0.80f), g_th.blob[1]);
        radialBlob((int)(hw * 0.50f), (int)(hh * 1.08f), (int)(hw * 0.75f), g_th.blob[2]);
        radialBlob(hw / 2, hh / 2, (int)(hw * 0.6f), g_th.blob[3]);

        g_px = sx; g_w = sw; g_h = sh; g_pitch = sp;
        g_cl = 0; g_ct = 0; g_cr = g_w; g_cb = g_h;
    }

    freeBackground();
    {
        HDC dc = CreateCompatibleDC(NULL);
        HGDIOBJ oldFull;
        if (!dc) { if (oldHalf) SelectObject(dcHalf, oldHalf); DeleteObject(bmpHalf); DeleteDC(dcHalf); return; }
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
        noiseOverlay(9);
        g_px = sx; g_w = sw; g_h = sh; g_pitch = sp;
        g_cl = 0; g_ct = 0; g_cr = g_w; g_cb = g_h;
    }

    if (oldHalf) SelectObject(dcHalf, oldHalf);
    DeleteObject(bmpHalf);
    DeleteDC(dcHalf);
    g_bgW = w; g_bgH = h;
    g_bgDirty = FALSE;
}

static HFONT mkFont(const wchar_t *face, int px, int weight)
{
    return CreateFontW(-PX(px), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

void rebuildFonts(void)
{
    releaseFonts();
    fBody    = mkFont(L"Microsoft YaHei UI", 13, FW_NORMAL);
    fBold    = mkFont(L"Microsoft YaHei UI", 13, FW_SEMIBOLD);
    fSmall   = mkFont(L"Microsoft YaHei UI", 12, FW_NORMAL);
    fTiny    = mkFont(L"Microsoft YaHei UI", 11, FW_NORMAL);
    fPage    = mkFont(L"Microsoft YaHei UI", 22, FW_SEMIBOLD);
    fSection = mkFont(L"Microsoft YaHei UI", 13, FW_SEMIBOLD);
    fMono    = mkFont(L"Consolas", 12, FW_NORMAL);
    fMonoSm  = mkFont(L"Consolas", 11, FW_NORMAL);
    fChip    = mkFont(L"Microsoft YaHei UI", 11, FW_NORMAL);
    fBtn     = mkFont(L"Microsoft YaHei UI", 12, FW_SEMIBOLD);
}

void releaseFonts(void)
{
    if (fBody)   { DeleteObject(fBody);   fBody = NULL; }
    if (fBold)   { DeleteObject(fBold);   fBold = NULL; }
    if (fSmall)  { DeleteObject(fSmall);  fSmall = NULL; }
    if (fTiny)   { DeleteObject(fTiny);   fTiny = NULL; }
    if (fPage)   { DeleteObject(fPage);   fPage = NULL; }
    if (fSection){ DeleteObject(fSection); fSection = NULL; }
    if (fMono)   { DeleteObject(fMono);   fMono = NULL; }
    if (fMonoSm) { DeleteObject(fMonoSm); fMonoSm = NULL; }
    if (fChip)   { DeleteObject(fChip);   fChip = NULL; }
    if (fBtn)    { DeleteObject(fBtn);    fBtn = NULL; }
}

void txt(RECT r, const wchar_t *s, DWORD c, HFONT f, UINT fmt)
{
    HGDIOBJ old = SelectObject(g_dc, f);
    SetTextColor(g_dc, RGB(R_OF(c), G_OF(c), B_OF(c)));
    SetBkMode(g_dc, TRANSPARENT);
    DrawTextW(g_dc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(g_dc, old);
}

void txtClip(RECT r, const wchar_t *s, DWORD c, HFONT f, UINT fmt)
{
    HGDIOBJ oldFont = SelectObject(g_dc, f);
    HRGN rg = CreateRectRgn(r.left, r.top, r.right, r.bottom);
    SelectClipRgn(g_dc, rg);
    SetTextColor(g_dc, RGB(R_OF(c), G_OF(c), B_OF(c)));
    SetBkMode(g_dc, TRANSPARENT);
    DrawTextW(g_dc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
    SelectClipRgn(g_dc, NULL);
    DeleteObject(rg);
    SelectObject(g_dc, oldFont);
}

int textW(HFONT f, const wchar_t *s)
{
    SIZE sz = {0, 0};
    HGDIOBJ old = SelectObject(g_dc, f);
    GetTextExtentPoint32W(g_dc, s, (int)wcslen(s), &sz);
    SelectObject(g_dc, old);
    return sz.cx;
}

static RECT expandBy(RECT r, int d)
{ r.left -= d; r.top -= d; r.right += d; r.bottom += d; return r; }

void glassPanel(RECT r, int rad, DWORD topC, DWORD botC, DWORD edge, BOOL shadow, int glowR)
{
    if (shadow) {
        int gr = glowR > 0 ? glowR : PX(18);
        rrGlow(expandBy(r, 0), rad, gr, ARGB(70, 0, 0, 0), PX(5));
    }

    rrFill(r, rad, topC, botC);
    rrStroke(r, rad, 1, edge);

    {
        RECT t = r;
        t.bottom = r.top + PX(2);
        rrStroke(t, rad, 1, ARGB(40, 255, 255, 255));
    }
}

void applyRoundedCorners(HWND hwnd)
{
    typedef HRESULT (WINAPI *PFN)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    PFN p = (PFN)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (p) {
        int pref = 2;
        DWORD border = 0xFFFFFFFE;
        p(hwnd, 33, &pref, sizeof(pref));
        p(hwnd, 34, &border, sizeof(border));
    }
    FreeLibrary(dwm);
}
