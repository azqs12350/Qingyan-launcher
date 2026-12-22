/* ============================================================================
 *  controls.cpp —— 命中区域、按钮、勾选、标签、进度条、滚动条、矢量图标
 * ==========================================================================*/
#include "app.h"

Hot g_hot[MAXHOT];
int g_hotN = 0, g_hover = 0, g_active = 0;
int g_pressId = 0, g_focusId = 0;
BOOL g_hotCollect = TRUE;

void HotAdd(int id, RECT r)
{
    if (id == 0 || !g_hotCollect) return;
    if (g_hotN < MAXHOT) { g_hot[g_hotN].id = id; g_hot[g_hotN].r = r; g_hotN++; }
}

BOOL HotRect(int id, RECT *out)
{
    int i;
    for (i = 0; i < g_hotN; i++)
        if (g_hot[i].id == id) { *out = g_hot[i].r; return TRUE; }
    return FALSE;
}

int HitTest(int x, int y)
{
    int i;
    if (g_modal) {
        for (i = 0; i < g_hotN; i++)
            if ((g_hot[i].id == ID_M_CANCEL || g_hot[i].id == ID_M_CONFIRM) &&
                x >= g_hot[i].r.left && x < g_hot[i].r.right &&
                y >= g_hot[i].r.top && y < g_hot[i].r.bottom)
                return g_hot[i].id;
        return ID_NONE;
    }
    /* 后绘制的控件在上层：从尾到头找，否则先加进来的大热区会吃掉后加的小热区 */
    for (i = g_hotN - 1; i >= 0; i--)
        if (x >= g_hot[i].r.left && x < g_hot[i].r.right &&
            y >= g_hot[i].r.top && y < g_hot[i].r.bottom)
            return g_hot[i].id;
    return ID_NONE;
}

/* -------------------------------------------------------------- 抗锯齿线段 */
static float segDist(float px, float py, float ax, float ay, float bx, float by)
{
    float dx = bx - ax, dy = by - ay;
    float den = dx * dx + dy * dy;
    float t = den > 0.0001f ? ((px - ax) * dx + (py - ay) * dy) / den : 0.0f;
    float qx, qy;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    qx = ax + t * dx; qy = ay + t * dy;
    return sqrtf((px - qx) * (px - qx) + (py - qy) * (py - qy));
}

void StrokeLine(int x0, int y0, int x1, int y1, int ww, DWORD c)
{
    int x, y, a = A_OF(c);
    float half = ww * 0.5f;
    int bx0 = (x0 < x1 ? x0 : x1) - ww - 1;
    int bx1 = (x0 > x1 ? x0 : x1) + ww + 1;
    int by0 = (y0 < y1 ? y0 : y1) - ww - 1;
    int by1 = (y0 > y1 ? y0 : y1) + ww + 1;
    if (bx0 < g_cl) bx0 = g_cl;
    if (by0 < g_ct) by0 = g_ct;
    if (bx1 > g_cr) bx1 = g_cr;
    if (by1 > g_cb) by1 = g_cb;
    for (y = by0; y < by1; y++) {
        for (x = bx0; x < bx1; x++) {
            float d = segDist((float)x + 0.5f, (float)y + 0.5f,
                              (float)x0, (float)y0, (float)x1, (float)y1) - half;
            float cov = 0.5f - d;
            if (cov <= 0.0f) continue;
            if (cov > 1.0f) cov = 1.0f;
            BlendPx(x, y, R_OF(c), G_OF(c), B_OF(c), (int)(a * cov));
        }
    }
}

/* ------------------------------------------------------------------- 按钮 */
static DWORD Dim(DWORD c, float k)
{
    return ARGB((int)(A_OF(c) * k), R_OF(c), G_OF(c), B_OF(c));
}

static int BtnPad(int style)
{
    switch (style) {
    case BTN_GHOST_SM:
    case BTN_PRIMARY_SM:
    case BTN_DANGER_SM: return PX(13);
    case BTN_GHOST:     return PX(18);
    default:            return PX(20);
    }
}

static HFONT BtnFont(int style)
{
    return (style == BTN_GHOST_SM || style == BTN_PRIMARY_SM || style == BTN_DANGER_SM) ? fSmall : fBold;
}

int ButtonWidth(const std::wstring &label, int style)
{
    int w = TextWidth(label, BtnFont(style)) + BtnPad(style) * 2;
    if (w < PX(72)) w = PX(72);
    return w;
}

void DrawButton(RECT r, int id, const std::wstring &label, int style, BOOL enabled)
{
    BOOL hov = (g_hover == id && enabled);
    int rad = PX(10);
    DWORD fillTop, fillBot, edge, fg;

    switch (style) {
    case BTN_PRIMARY:
    case BTN_PRIMARY_SM:
        fillTop = ARGB(248, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        fillBot = ARGB(206, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        if (hov) {
            fillTop = ARGB(255, (R_OF(g_accent) + 255) / 2, (G_OF(g_accent) + 255) / 2, (B_OF(g_accent) + 255) / 2);
            fillBot = ARGB(238, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        }
        edge = ARGB(120, 255, 255, 255);
        fg = ARGB(255, 18, 20, 27);
        if (!enabled) {
            fillTop = Dim(fillTop, 0.5f);
            fillBot = Dim(fillBot, 0.45f);
            fg = ARGB(150, 235, 238, 245);
        }
        break;
    case BTN_DANGER:
    case BTN_DANGER_SM:
        fillTop = ARGB(232, 228, 88, 100);
        fillBot = ARGB(208, 202, 62, 78);
        if (hov) { fillTop = ARGB(255, 240, 104, 116); fillBot = ARGB(236, 214, 70, 86); }
        edge = ARGB(110, 255, 255, 255);
        fg = ARGB(255, 255, 255, 255);
        if (!enabled) {
            fillTop = Dim(fillTop, 0.45f);
            fillBot = Dim(fillBot, 0.4f);
            fg = ARGB(150, 255, 255, 255);
        }
        break;
    default: /* GHOST */
        fillTop = hov ? ARGB(74, 255, 255, 255) : ARGB(38, 255, 255, 255);
        fillBot = hov ? ARGB(58, 255, 255, 255) : ARGB(24, 255, 255, 255);
        edge = hov ? ARGB(96, 255, 255, 255) : ARGB(48, 255, 255, 255);
        fg = enabled ? g_th.text : g_th.sub;
        break;
    }

    RRFill(r, rad, fillTop, fillBot);
    RRStroke(r, rad, 1, edge);
    DrawStr(r, label, fg, BtnFont(style), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (enabled) HotAdd(id, r);
}

/* ---------------------------------------------------------------- 复选框 */
void DrawCheck(RECT r, int id, BOOL checked, BOOL enabled)
{
    int rad = PX(6);
    DWORD edge;
    if (checked) {
        DWORD a = ARGB(242, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        RRFill(r, rad, a, ARGB(196, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        RRStroke(r, rad, 1, ARGB(120, 255, 255, 255));
        IconCheckMark((r.left + r.right) / 2, (r.top + r.bottom) / 2, r.bottom - r.top,
                      ARGB(255, 20, 23, 32));
    } else {
        edge = (g_hover == id && enabled) ? ARGB(96, 255, 255, 255) : g_th.line;
        RRFill(r, rad, g_th.field, g_th.field);
        RRStroke(r, rad, 1, edge);
    }
    if (!enabled) {
        /* 禁用态：整体压暗一层，保持与可用项可区分 */
        RRFill(r, rad, ARGB(56, 0, 0, 0), ARGB(56, 0, 0, 0));
    }
    if (enabled) HotAdd(id, r);
}

/* ------------------------------------------------------------------- 标签 */
int DrawPill(int x, int y, const std::wstring &label, DWORD fg, DWORD bg, DWORD edge)
{
    int h = PX(20), pad = PX(8);
    int w = TextWidth(label, fTiny) + pad * 2;
    RECT r = { x, y, x + w, y + h };
    RRFill(r, h / 2, bg, bg);
    if (A_OF(edge)) RRStroke(r, h / 2, 1, edge);
    DrawStr(r, label, fg, fTiny, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return w;
}

/* ---------------------------------------------------------------- 进度条 */
void DrawProgressBar(RECT r, int percent, BOOL slim)
{
    int h = r.bottom - r.top;
    DWORD track = ARGB(30, 255, 255, 255);
    DWORD fTop = ARGB(240, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
    DWORD fBot = ARGB(190, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
    int w;
    RRFill(r, h / 2, track, track);
    RRStroke(r, h / 2, 1, ARGB(20, 255, 255, 255));
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    w = (int)((float)(r.right - r.left) * percent / 100.0f);
    if (w < PX(6) && percent > 0) w = PX(6);
    if (w > r.right - r.left) w = r.right - r.left;
    if (w > 0) {
        RECT f = { r.left, r.top, r.left + w, r.bottom };
        RRFill(f, h / 2, fTop, fBot);
        if (!slim) {
            RECT g = { r.left, r.top + 1, r.left + w, r.top + h / 2 };
            RRFill(g, h / 4, ARGB(40, 255, 255, 255), ARGB(0, 255, 255, 255));
        }
    }
}

/* ---------------------------------------------------------------- 滚动条 */
void DrawScrollBar(RECT rc)
{
    int contentH = g_contentH, viewH = g_viewH;
    int trackTop, trackH, thumbH, travel, thumbY, bx;
    if (contentH <= viewH + PX(4)) return;

    trackTop = ChromeHeight() + PX(82);
    trackH = viewH;
    thumbH = (int)((float)trackH * (float)viewH / (float)contentH);
    travel = trackH - thumbH;
    thumbY = trackTop + ((contentH > viewH && travel > 0)
                         ? (int)((float)travel * (float)g_scroll / (float)(contentH - viewH)) : 0);
    bx = rc.right - PX(9);
    if (thumbH < PX(44)) thumbH = PX(44);
    if (thumbY < trackTop) thumbY = trackTop;
    if (thumbY + thumbH > trackTop + trackH) thumbY = trackTop + trackH - thumbH;
    {
        RECT tb = { bx, trackTop, bx + PX(3), trackTop + trackH };
        RECT th = { bx, thumbY, bx + PX(3), thumbY + thumbH };
        RRFill(tb, PX(2), ARGB(16, 255, 255, 255), ARGB(16, 255, 255, 255));
        RRFill(th, PX(2), ARGB(105, 255, 255, 255), ARGB(105, 255, 255, 255));
    }
}

/* ------------------------------------------------------------------- 图标 */
void IconCheckMark(int cx, int cy, int size, DWORD c)
{
    int s = size;
    float h = (float)s * 0.26f;
    StrokeLine((int)(cx - s * 0.28f), (int)(cy + s * 0.02f),
               (int)(cx - s * 0.08f), (int)(cy + s * 0.22f), PX(2) + 1, c);
    StrokeLine((int)(cx - s * 0.08f), (int)(cy + s * 0.22f),
               (int)(cx + s * 0.30f), (int)(cy - s * 0.24f), PX(2) + 1, c);
    (void)h;
}

void IconWarn(int cx, int cy, int size, DWORD c)
{
    float s = (float)size;
    StrokeLine((int)(cx), (int)(cy - s * 0.42f), (int)(cx - s * 0.44f), (int)(cy + s * 0.36f), PX(1) + 1, c);
    StrokeLine((int)(cx - s * 0.44f), (int)(cy + s * 0.36f), (int)(cx + s * 0.44f), (int)(cy + s * 0.36f), PX(1) + 1, c);
    StrokeLine((int)(cx + s * 0.44f), (int)(cy + s * 0.36f), (int)(cx), (int)(cy - s * 0.42f), PX(1) + 1, c);
    StrokeLine((int)(cx), (int)(cy - s * 0.10f), (int)(cx), (int)(cy + s * 0.14f), PX(1) + 1, c);
    CircleFill(cx, (int)(cy + s * 0.26f), PX(3), c);
}

void IconFolder(int x, int y, int size, DWORD c)
{
    RECT r = { x + size / 10, y + size / 3, x + size - size / 10, y + size - size / 6 };
    RRFill(r, PX(3), c, c);
    RectFill(x + size / 10, y + size / 6, size / 2, size / 4, c);
}

void IconOpen(int x, int y, int size, DWORD c)
{
    RECT r = { x + size / 8, y + size / 3, x + size - size / 8, y + size - size / 8 };
    RRStroke(r, PX(3), PX(1) + 1, c);
    StrokeLine(x + size / 2, y + size / 8, x + size - size / 6, y + size / 8, PX(1) + 1, c);
    StrokeLine(x + size - size / 6, y + size / 8, x + size - size / 6, y + size / 3, PX(1) + 1, c);
    StrokeLine(x + size / 2 + PX(2), y + size / 2, x + size - size / 6, y + size / 6, PX(1) + 1, c);
}

void IconSearch(int x, int y, int size, DWORD c)
{
    int cx = x + (int)(size * 0.42f), cy = y + (int)(size * 0.42f), d = (int)(size * 0.62f);
    CircleRing(cx, cy, d, PX(1) + 1, c);
    StrokeLine(cx + d / 3, cy + d / 3, x + size - PX(2), y + size - PX(2), PX(1) + 1, c);
}

void IconNav(int cx, int cy, int kind, DWORD c)
{
    int s = PX(9);
    if (kind == 0) {                     /* 简单模式：闪电 */
        StrokeLine(cx + PX(3), cy - s, cx - PX(4), cy + PX(1), PX(1) + 1, c);
        StrokeLine(cx - PX(4), cy + PX(1), cx + PX(1), cy + PX(1), PX(1) + 1, c);
        StrokeLine(cx + PX(1), cy + PX(1), cx - PX(3), cy + s, PX(1) + 1, c);
        StrokeLine(cx - PX(3), cy + s, cx + PX(4), cy - PX(1), PX(1) + 1, c);
        StrokeLine(cx + PX(4), cy - PX(1), cx + PX(2), cy - PX(1) - 1, PX(1) + 1, c);
    } else if (kind == 1) {              /* 高级模式：三条分级线 */
        RectFill(cx - s, cy - PX(5), s * 2, PX(1) + 1, c);
        RectFill(cx - s, cy, s * 2 - PX(4), PX(1) + 1, c);
        RectFill(cx - s, cy + PX(5), s * 2 - PX(8), PX(1) + 1, c);
    } else {                             /* 指定清除：靶心 */
        CircleRing(cx, cy, s * 2, PX(1) + 1, c);
        CircleFill(cx, cy, PX(7), c);
        RectFill(cx, cy - s - PX(1), PX(1) + 1, PX(4), c);
        RectFill(cx, cy + s - PX(2), PX(1) + 1, PX(4), c);
        RectFill(cx - s - PX(1), cy, PX(4), PX(1) + 1, c);
        RectFill(cx + s - PX(2), cy, PX(4), PX(1) + 1, c);
    }
}

void IconTrash(int cx, int cy, int size, DWORD c)
{
    int s = size / 2;
    RECT body = { cx - s / 2, cy - s / 4, cx + s / 2, cy + s };
    RRStroke(body, PX(3), PX(1) + 1, c);
    RectFill(cx - s / 2 - PX(2), cy - s / 4 - PX(1), s + PX(4), PX(2), c);
    RectFill(cx - PX(3), cy - s / 4 - PX(4), PX(6), PX(3), c);
    RectFill(cx - PX(2), cy + PX(1), PX(1) + 1, s / 2, c);
    RectFill(cx + PX(1), cy + PX(1), PX(1) + 1, s / 2, c);
}

void IconDots(int x, int y, int size, DWORD c)
{
    CircleFill(x + size / 6, y + size / 2, PX(4), c);
    CircleFill(x + size / 2, y + size / 2, PX(4), c);
    CircleFill(x + size - size / 6, y + size / 2, PX(4), c);
}
