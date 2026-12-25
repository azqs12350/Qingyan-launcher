/* ============================================================================
 *  shell.cpp —— 窗口外壳：标题栏、侧边栏、状态栏、内容区、确认弹窗
 * ==========================================================================*/
#include "app.h"

static DWORD Soft(DWORD c, int alpha)
{
    return ARGB(alpha, R_OF(c), G_OF(c), B_OF(c));
}

int ChromeHeight(void) { return PX(48); }
int SideWidth(void) { return PX(212); }

/* --------------------------------------------------------------- 标题栏 */
void PaintTitleBar(RECT rc, HWND hwnd)
{
    int cy = PX(24);
    int x = PX(18);

    VGradFill(0, 0, rc.right, ChromeHeight(), g_th.chromeT, g_th.chromeB);
    RectFill(0, ChromeHeight() - 1, rc.right, 1, g_th.line);

    /* 品牌图标：圆角方块 + “清”字 */
    {
        RECT ic = { x, cy - PX(13), x + PX(26), cy + PX(13) };
        RRFill(ic, PX(8), ARGB(236, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)),
               ARGB(196, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        RRStroke(ic, PX(8), 1, ARGB(90, 255, 255, 255));
        DrawStr(ic, L"清", ARGB(255, 20, 22, 30), fBold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    DrawStr(RECT{ x + PX(38), cy - PX(18), x + PX(160), cy + PX(2) },
           L"清匣", g_th.text, fBrand, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawStr(RECT{ x + PX(38), cy + PX(1), x + PX(160), cy + PX(17) },
           L"Cleaner · 本地清理工具", g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    /* 右侧窗口按钮 */
    {
        int bw = PX(44), top = 0, bot = ChromeHeight();
        RECT mn = { rc.right - bw * 3, top, rc.right - bw * 2, bot };
        RECT mx = { rc.right - bw * 2, top, rc.right - bw, bot };
        RECT cl = { rc.right - bw, top, rc.right, bot };

        if (g_hover == ID_MIN) RectFill(mn.left, mn.top, bw, bot, ARGB(34, 255, 255, 255));
        if (g_hover == ID_MAX) RectFill(mx.left, mx.top, bw, bot, ARGB(34, 255, 255, 255));
        if (g_hover == ID_CLOSE) RectFill(cl.left, cl.top, bw, bot, ARGB(196, 196, 52, 64));

        StrokeLine(mn.left + PX(16), mn.top + PX(24), mn.left + PX(28), mn.top + PX(24), PX(1) + 1, g_th.sub);
        RRStroke(RECT{ mx.left + PX(16), mx.top + PX(17), mx.left + PX(28), mx.top + PX(29) },
                 PX(2), PX(1) + 1, g_th.sub);
        {
            DWORD cc = (g_hover == ID_CLOSE) ? ARGB(255, 255, 255, 255) : g_th.sub;
            StrokeLine(cl.left + PX(16), cl.top + PX(18), cl.left + PX(28), cl.top + PX(30), PX(1) + 1, cc);
            StrokeLine(cl.left + PX(28), cl.top + PX(18), cl.left + PX(16), cl.top + PX(30), PX(1) + 1, cc);
        }
        HotAdd(ID_MIN, mn);
        HotAdd(ID_MAX, mx);
        HotAdd(ID_CLOSE, cl);
    }
    (void)hwnd;
}

/* --------------------------------------------------------------- 侧边栏 */
static void SideNavItem(int x, int y, int w, int h, int id, int kind,
                        const std::wstring &label, const std::wstring &hint, BOOL active)
{
    RECT r = { x, y, x + w, y + h };
    BOOL hov = (g_hover == id);
    DWORD fg = active ? g_th.text : (hov ? g_th.text : g_th.sub);

    if (active) {
        RRFill(r, PX(11), ARGB(34, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)),
               ARGB(16, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        RRStroke(r, PX(11), 1, ARGB(70, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        RectFill(r.left + PX(1), r.top + PX(10), PX(2) + 1, h - PX(20),
                 ARGB(230, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
    } else if (hov) {
        RRFill(r, PX(11), ARGB(30, 255, 255, 255), ARGB(14, 255, 255, 255));
    }

    IconNav(r.left + PX(20), r.top + h / 2, kind,
            active ? ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)) : g_th.sub);
    DrawStr(RECT{ r.left + PX(36), r.top + PX(4), r.right - PX(8), r.top + PX(24) },
           label, fg, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawStr(RECT{ r.left + PX(36), r.top + PX(22), r.right - PX(8), r.top + PX(40) },
           hint, active ? g_th.sub : g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    HotAdd(id, r);
}

void PaintSidebar(RECT rc)
{
    int top = ChromeHeight();
    int bottom = rc.bottom;
    int nx = PX(12), nw = SideWidth() - PX(24);
    int i;

    VGradFill(0, top, SideWidth(), bottom - top, g_th.sideT, g_th.sideB);
    RectFill(SideWidth() - 1, top, 1, bottom - top, g_th.sideEdge);

    SectionText(nx + PX(8), top + PX(14), nw, L"清理方式", g_th.sub2);

    {
        static const wchar_t *labels[3] = { L"简单模式", L"高级模式", L"指定清除" };
        static const wchar_t *hints[3]  = { L"一次扫描，安全清理", L"逐项确认，自己决定", L"按目录处理，可还原" };
        int ny = top + PX(38);
        for (i = 0; i < 3; i++) {
            SideNavItem(nx, ny + i * PX(52), nw, PX(46), ID_NAV1 + i, i, labels[i], hints[i],
                        g_mode == i);
        }
    }

    /* 底部：提权卡片 / 范围说明 / 主题点 / 版本 */
    {
        int sbottom = bottom - PX(10);
        int vy = sbottom - PX(24);
        int dy = vy - PX(26);
        int ty = dy - PX(14) - PX(132);
        int ay = ty - PX(10) - PX(96);

        /* 身份卡片 */
        {
            RECT card = { nx, ay, nx + nw, ay + PX(98) };
            GlassPanel(card, PX(12), ARGB(26, 255, 255, 255), ARGB(10, 255, 255, 255),
                       g_th.panelEdge, FALSE, 0);
            CircleFill(nx + PX(18), ay + PX(20), PX(8),
                       g_admin ? ARGB(255, 120, 220, 160) : ARGB(255, 255, 190, 110));
            DrawStr(RECT{ nx + PX(30), ay + PX(10), nx + nw - PX(8), ay + PX(30) },
                   g_admin ? L"管理员身份" : L"普通用户", g_th.text, fBold,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawStr(RECT{ nx + PX(12), ay + PX(32), nx + nw - PX(8), ay + PX(52) },
                   g_admin ? L"可清理系统级目录" : L"部分系统目录需提权", g_th.sub2, fTiny,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            {
                RECT br = { nx + PX(10), ay + PX(58), nx + nw - PX(10), ay + PX(88) };
                DrawButton(br, ID_ELEVATE, g_admin ? L"已具备管理员权限" : L"以管理员身份重启",
                           BTN_GHOST_SM, g_admin ? FALSE : TRUE);
            }
        }

        /* 范围说明 */
        {
            RECT card = { nx, ty, nx + nw, ty + PX(132) };
            GlassPanel(card, PX(12), ARGB(26, 255, 255, 255), ARGB(10, 255, 255, 255),
                       g_th.panelEdge, FALSE, 0);
            DrawStr(RECT{ nx + PX(12), ty + PX(6), nx + nw - PX(8), ty + PX(26) },
                   L"清理范围", g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawStr(RECT{ nx + PX(12), ty + PX(30), nx + nw - PX(6), ty + PX(50) },
                   L"· 个人文件夹与 OneDrive 跳过", g_th.sub2, fTiny,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            DrawStr(RECT{ nx + PX(12), ty + PX(50), nx + nw - PX(6), ty + PX(70) },
                   L"· 只删缓存与临时文件", g_th.sub2, fTiny,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawStr(RECT{ nx + PX(12), ty + PX(70), nx + nw - PX(6), ty + PX(90) },
                   L"· 回收站与敏感项需确认", g_th.sub2, fTiny,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawStr(RECT{ nx + PX(12), ty + PX(92), nx + nw - PX(6), ty + PX(110) },
                   g_admin ? L"· 管理员下可清理系统项" : L"· 提权后可清理系统项", g_th.sub2, fTiny,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            {
                int excl = ExcludeCount();
                RECT er = { nx + PX(8), ty + PX(110), nx + nw - PX(4), ty + PX(130) };
                BOOL hov = (g_hover == ID_EXCLUDE);
                std::wstring tip = L"· 排除名单 " + std::to_wstring(excl) + L" 条（点此编辑）";
                if (hov) RRFill(er, PX(7), ARGB(30, 255, 255, 255), ARGB(18, 255, 255, 255));
                DrawStr(RECT{ nx + PX(12), ty + PX(110), nx + nw - PX(6), ty + PX(130) },
                       tip, hov ? g_th.text : g_th.sub2, fTiny,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                HotAdd(ID_EXCLUDE, er);
            }
        }

        /* 主题色点 */
        {
            int dot = PX(11), gap = PX(7);
            int totalW = PaletteCount() * dot + (PaletteCount() - 1) * gap;
            int x0 = nx + (nw - totalW) / 2;
            for (i = 0; i < PaletteCount(); i++) {
                int cx = x0 + i * (dot + gap) + dot / 2;
                BOOL active = (i == g_palIdx);
                BOOL hov = (g_hover == ID_DOT0 + i);
                DWORD col;
                switch (i) {
                case 0: col = ARGB(255, 168, 186, 255); break;
                case 1: col = ARGB(255, 226, 230, 238); break;
                case 2: col = ARGB(255, 150, 226, 236); break;
                case 3: col = ARGB(255, 208, 194, 255); break;
                case 4: col = ARGB(255, 255, 190, 214); break;
                case 5: col = ARGB(255, 255, 214, 172); break;
                case 6: col = ARGB(255, 168, 236, 198); break;
                case 7: col = ARGB(255, 150, 240, 230); break;
                }
                CircleFill(cx, dy + PX(9), dot, col);
                if (active) CircleRing(cx, dy + PX(9), dot + PX(6), PX(1) + 1, Soft(g_accent, 200));
                else if (hov) CircleRing(cx, dy + PX(9), dot + PX(5), PX(1) + 1, ARGB(90, 255, 255, 255));
                {
                    RECT hr = { cx - dot, dy, cx + dot, dy + PX(20) };
                    HotAdd(ID_DOT0 + i, hr);
                }
            }

        }

        DrawStr(RECT{ nx, vy, nx + nw, vy + PX(22) },
               L"v0.1.0 · C++ 原生版", g_th.sub2, fTiny, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

/* --------------------------------------------------------------- 状态栏 */
void PaintStatusBar(RECT rc)
{
    int h = PX(34);
    int top = rc.bottom - h;

    VGradFill(0, top, rc.right, h, g_th.chromeT, g_th.chromeB);
    RectFill(0, top, rc.right, 1, g_th.line);

    {
        DWORD col = ARGB(255, 120, 220, 160);
        if (g_statusTone == 1) col = ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        if (g_statusTone == 2) col = ARGB(255, 255, 176, 120);
        CircleFill(SideWidth() + PX(22), top + h / 2, PX(6), col);
    }
    DrawStr(RECT{ SideWidth() + PX(34), top, rc.right - PX(240), top + h },
           g_statusText, g_th.sub, fSmall,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    DrawStr(RECT{ rc.right - PX(260), top, rc.right - PX(20), top + h },
           (g_admin ? std::wstring(L"管理员") : std::wstring(L"普通用户")) +
           L"　·　" + (g_scanning || g_cleaning || g_tgtScanning || g_tgtTrashing ? L"忙碌" : L"就绪"),
           g_th.sub2, fTiny, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

/* --------------------------------------------------------------- 内容区 */
void PaintContent(RECT rc)
{
    int cw = PX(940);
    int contentW = rc.right - rc.left;
    int cx, pageTop, pageBottom, y, slide = 0;
    RECT saved;
    int titleY = rc.top + PX(20);

    if (cw > contentW - PX(56)) cw = contentW - PX(56);
    if (cw < PX(320)) cw = PX(320);
    cx = rc.left + (contentW - cw) / 2;

    /* 页头 */
    {
        const wchar_t *title = L"简单模式";
        const wchar_t *sub   = L"一次扫描，把可安全删除的临时文件和缓存清掉";
        if (g_mode == MODE_ADVANCED) { title = L"高级模式"; sub = L"逐项确认风险后再决定清理哪些内容"; }
        if (g_mode == MODE_TARGET)   { title = L"指定清除"; sub = L"按目录处理 AppData 等位置，移入回收站仍可还原"; }

        DrawStr(RECT{ cx, titleY, cx + cw - PX(180), titleY + PX(34) },
               title, g_th.text, fPage, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawStr(RECT{ cx, titleY + PX(32), cx + cw, titleY + PX(54) },
               sub, g_th.sub2, fSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        /* 页头右侧：扫描时间 / 忙碌状态 */
        {
            std::wstring right;
            if (g_scanning || g_cleaning) right = L"扫描进行中";
            else if (!g_scannedAt.empty() && (g_mode != MODE_TARGET)) right = L"上次扫描 " + g_scannedAt;
            else if (g_mode == MODE_TARGET && !g_tgtScannedAt.empty()) right = L"上次扫描 " + g_tgtScannedAt;
            if (!right.empty())
                DrawStr(RECT{ cx + cw - PX(280), titleY + PX(4), cx + cw, titleY + PX(26) },
                       right, g_th.sub2, fTiny, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    pageTop = rc.top + PX(84);
    pageBottom = rc.bottom - PX(10);
    if (g_mode == MODE_TARGET) { g_scroll = 0; g_scrollTarget = 0; }
    g_viewH = pageBottom - pageTop;
    if (g_pageT < 1000) slide = (int)((float)PX(16) * (1.0f - (float)g_pageT / 1000.0f));

    saved = g_pclip;
    {
        RECT area = { rc.left, pageTop, rc.right, pageBottom };
        g_pclip = RcIsect(g_pclip, area);
        ClipApply(area);
    }

    y = pageTop - g_scroll + slide;
    {
        int h = 0;
        if (g_mode == MODE_SIMPLE)        h = PageSimple(cx, y, cw);
        else if (g_mode == MODE_ADVANCED) h = PageAdvanced(cx, y, cw);
        else                              h = PageTarget(cx, y, cw, pageBottom - pageTop);
        g_contentH = h + PX(24);
    }

    g_pclip = saved;
    ClipApply(g_pclip);

    /* 滚动条（只在内容超出时出现） */
    {
        RECT sb = { rc.left, pageTop, rc.right, pageBottom };
        RECT saved2 = g_pclip;
        g_pclip = sb;
        ClipApply(sb);
        DrawScrollBar(rc);
        g_pclip = saved2;
        ClipApply(g_pclip);
    }
}

/* --------------------------------------------------------------- 弹窗 */
void PaintModal(RECT rc)
{
    int n = (int)g_modalRows.size();
    int w = PX(470);
    int rowH = PX(28);
    int h = PX(116) + n * rowH + (n > 0 ? PX(16) : 0) + PX(46) + PX(52) + PX(20);
    int x, y, i;
    RECT card;
    DWORD accent = g_modalKind == 1 ? ARGB(255, 255, 140, 140) : g_accent;

    if (n > 6) { n = 6; h = PX(116) + n * rowH + PX(16) + PX(46) + PX(52) + PX(20); }
    if (w > rc.right - PX(40)) w = rc.right - PX(40);
    x = (rc.right - w) / 2;
    y = rc.top + (rc.bottom - rc.top - h) / 2;
    card = { x, y, x + w, y + h };

    RectFill(0, 0, rc.right, rc.bottom, ARGB(176, 4, 5, 9));
    GlassPanel(card, PX(16), ARGB(240, 33, 35, 45), ARGB(234, 19, 20, 27),
               ARGB(70, 255, 255, 255), TRUE, PX(24));

    IconWarn(x + PX(34), y + PX(34), PX(24), accent);
    DrawStr(RECT{ x + PX(58), y + PX(18), x + w - PX(24), y + PX(42) },
           g_modalTitle, g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawStr(RECT{ x + PX(24), y + PX(48), x + w - PX(24), y + PX(88) },
           g_modalSubtitle, g_th.sub, fSmall,
           DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);

    {
        int ry = y + PX(96);
        for (i = 0; i < n; i++) {
            RECT rr = { x + PX(24), ry, x + w - PX(24), ry + rowH };
            RectFill(rr.left, rr.bottom - 1, rr.right - rr.left, 1, g_th.line);
            DrawStr(RECT{ rr.left, ry, rr.right - PX(100), ry + rowH },
                   g_modalRows[i].first, g_th.text, fSmall,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            DrawStr(RECT{ rr.right - PX(96), ry, rr.right, ry + rowH },
                   g_modalRows[i].second, g_th.sub, fSmall,
                   DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            ry += rowH;
        }
        if ((int)g_modalRows.size() > n) {
            DrawStr(RECT{ x + PX(24), ry, x + w - PX(24), ry + PX(20) },
                   L"…… 另有 " + std::to_wstring((int)g_modalRows.size() - n) + L" 项",
                   g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            ry += PX(20);
        }
        if (n > 0) ry += PX(14);

        /* 合计 */
        {
            RECT tr = { x + PX(24), ry, x + w - PX(24), ry + PX(36) };
            RRFill(tr, PX(10), ARGB(30, 255, 255, 255), ARGB(18, 255, 255, 255));
            DrawStr(RECT{ tr.left + PX(14), tr.top, tr.right - PX(130), tr.bottom },
                   g_modalTotalLabel, g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawStr(RECT{ tr.right - PX(140), tr.top, tr.right - PX(14), tr.bottom },
                   g_modalTotal, ARGB(255, R_OF(accent), G_OF(accent), B_OF(accent)),
                   fBold, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            ry += PX(36);
        }
        DrawStr(RECT{ x + PX(24), ry + PX(6), x + w - PX(24), ry + PX(46) },
               g_modalNote, g_th.sub2, fTiny, DT_LEFT | DT_WORDBREAK);
    }

    /* 按钮 */
    {
        int bh = PX(38), by = y + h - PX(24) - bh;
        int bw1 = ButtonWidth(g_modalConfirmText, BTN_PRIMARY);
        int bw2 = ButtonWidth(L"取消", BTN_GHOST);
        RECT cr = { x + w - PX(24) - bw1, by, x + w - PX(24), by + bh };
        RECT cc = { cr.left - PX(10) - bw2, by, cr.left - PX(10), by + bh };

        DrawButton(cc, ID_M_CANCEL, L"取消", BTN_GHOST, TRUE);
        DrawButton(cr, ID_M_CONFIRM, g_modalConfirmText, g_modalKind == 1 ? BTN_DANGER : BTN_PRIMARY, TRUE);
    }
}

/* --------------------------------------------------------------- 总绘制 */
void Paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc, dirty;
    int w, h;
    BOOL full;

    GetClientRect(hwnd, &rc);
    w = rc.right;
    h = rc.bottom;
    if (w <= 0 || h <= 0) { EndPaint(hwnd, &ps); return; }

    if (!g_dc) g_dc = CreateCompatibleDC(hdc);

    /* 拖动窗口尺寸期间：直接把上一帧拉伸过去，避免每一步都重建帧缓冲 + 全量重绘 */
    if (g_resizing && g_bmp && g_px && g_w > 0 && g_h > 0 && (g_w != w || g_h != h)) {
        SetStretchBltMode(hdc, COLORONCOLOR);
        StretchBlt(hdc, 0, 0, w, h, g_dc, 0, 0, g_w, g_h, SRCCOPY);
        EndPaint(hwnd, &ps);
        return;
    }

    EnsureFramebuffer(w, h);
    if (!g_px) { EndPaint(hwnd, &ps); return; }

    dirty = ps.rcPaint;
    /* 整窗、动画进行中、背景失效 —— 这几种情况只能全量重绘 */
    if (dirty.right <= dirty.left || dirty.bottom <= dirty.top) full = TRUE;
    else if (g_themeT < 1000 || g_pageT < 1000 || g_bgDirty) full = TRUE;
    else if (g_scroll != g_scrollTarget || g_tScroll != g_tScrollTarget) full = TRUE;
    else if (dirty.left <= 0 && dirty.top <= 0 && dirty.right >= w && dirty.bottom >= h) full = TRUE;
    else full = FALSE;
    if (!full) dirty = RcIsect(dirty, rc);
    else { dirty.left = 0; dirty.top = 0; dirty.right = w; dirty.bottom = h; }
    if (dirty.right <= dirty.left || dirty.bottom <= dirty.top) { EndPaint(hwnd, &ps); return; }

    /* 主题过渡插值 */
    if (g_themeT < 1000) {
        static DWORD last = 0;
        DWORD now = GetTickCount();
        float t;
        /* 新一次过渡：起点回拨一帧，首帧就能推进；不能把 last 设成 now，
           否则每帧算出的时间差都是 0，进度永远停在 0，换肤看起来毫无反应 */
        if (g_themeT <= 0) last = now - 16;
        else if (last == 0) last = now - 16;
        g_themeT += (int)((now - last) * 1000 / 240);
        if (g_themeT > 1000) g_themeT = 1000;
        last = now;
        t = (float)g_themeT / 1000.0f;
        t = t * t * (3.0f - 2.0f * t);
        {
            Theme a = g_thFrom, b = g_thTo;
            g_th.text = ARGB((int)(A_OF(a.text) + (A_OF(b.text) - A_OF(a.text)) * t),
                             (int)(R_OF(a.text) + (R_OF(b.text) - R_OF(a.text)) * t),
                             (int)(G_OF(a.text) + (G_OF(b.text) - G_OF(a.text)) * t),
                             (int)(B_OF(a.text) + (B_OF(b.text) - B_OF(a.text)) * t));
            g_th.sub = ARGB((int)(A_OF(a.sub) + (A_OF(b.sub) - A_OF(a.sub)) * t),
                            (int)(R_OF(a.sub) + (R_OF(b.sub) - R_OF(a.sub)) * t),
                            (int)(G_OF(a.sub) + (G_OF(b.sub) - G_OF(a.sub)) * t),
                            (int)(B_OF(a.sub) + (B_OF(b.sub) - B_OF(a.sub)) * t));
            g_th.sub2 = ARGB((int)(A_OF(a.sub2) + (A_OF(b.sub2) - A_OF(a.sub2)) * t),
                             (int)(R_OF(a.sub2) + (R_OF(b.sub2) - R_OF(a.sub2)) * t),
                             (int)(G_OF(a.sub2) + (G_OF(b.sub2) - G_OF(a.sub2)) * t),
                             (int)(B_OF(a.sub2) + (B_OF(b.sub2) - B_OF(a.sub2)) * t));
            g_th.panelT = ARGB((int)(A_OF(a.panelT) + (A_OF(b.panelT) - A_OF(a.panelT)) * t),
                               (int)(R_OF(a.panelT) + (R_OF(b.panelT) - R_OF(a.panelT)) * t),
                               (int)(G_OF(a.panelT) + (G_OF(b.panelT) - G_OF(a.panelT)) * t),
                               (int)(B_OF(a.panelT) + (B_OF(b.panelT) - B_OF(a.panelT)) * t));
            g_th.panelB = ARGB((int)(A_OF(a.panelB) + (A_OF(b.panelB) - A_OF(a.panelB)) * t),
                               (int)(R_OF(a.panelB) + (R_OF(b.panelB) - R_OF(a.panelB)) * t),
                               (int)(G_OF(a.panelB) + (G_OF(b.panelB) - G_OF(a.panelB)) * t),
                               (int)(B_OF(a.panelB) + (B_OF(b.panelB) - B_OF(a.panelB)) * t));
            g_th.panelEdge = ARGB((int)(A_OF(a.panelEdge) + (A_OF(b.panelEdge) - A_OF(a.panelEdge)) * t),
                                  (int)(R_OF(a.panelEdge) + (R_OF(b.panelEdge) - R_OF(a.panelEdge)) * t),
                                  (int)(G_OF(a.panelEdge) + (G_OF(b.panelEdge) - G_OF(a.panelEdge)) * t),
                                  (int)(B_OF(a.panelEdge) + (B_OF(b.panelEdge) - B_OF(a.panelEdge)) * t));
            g_th.sideT = ARGB((int)(A_OF(a.sideT) + (A_OF(b.sideT) - A_OF(a.sideT)) * t),
                              (int)(R_OF(a.sideT) + (R_OF(b.sideT) - R_OF(a.sideT)) * t),
                              (int)(G_OF(a.sideT) + (G_OF(b.sideT) - G_OF(a.sideT)) * t),
                              (int)(B_OF(a.sideT) + (B_OF(b.sideT) - B_OF(a.sideT)) * t));
            g_th.sideB = ARGB((int)(A_OF(a.sideB) + (A_OF(b.sideB) - A_OF(a.sideB)) * t),
                              (int)(R_OF(a.sideB) + (R_OF(b.sideB) - R_OF(a.sideB)) * t),
                              (int)(G_OF(a.sideB) + (G_OF(b.sideB) - G_OF(a.sideB)) * t),
                              (int)(B_OF(a.sideB) + (B_OF(b.sideB) - B_OF(a.sideB)) * t));
            g_th.sideEdge = ARGB((int)(A_OF(a.sideEdge) + (A_OF(b.sideEdge) - A_OF(a.sideEdge)) * t),
                                 (int)(R_OF(a.sideEdge) + (R_OF(b.sideEdge) - R_OF(a.sideEdge)) * t),
                                 (int)(G_OF(a.sideEdge) + (G_OF(b.sideEdge) - G_OF(a.sideEdge)) * t),
                                 (int)(B_OF(a.sideEdge) + (B_OF(b.sideEdge) - B_OF(a.sideEdge)) * t));
            g_th.chromeT = ARGB((int)(A_OF(a.chromeT) + (A_OF(b.chromeT) - A_OF(a.chromeT)) * t),
                                (int)(R_OF(a.chromeT) + (R_OF(b.chromeT) - R_OF(a.chromeT)) * t),
                                (int)(G_OF(a.chromeT) + (G_OF(b.chromeT) - G_OF(a.chromeT)) * t),
                                (int)(B_OF(a.chromeT) + (B_OF(b.chromeT) - B_OF(a.chromeT)) * t));
            g_th.chromeB = ARGB((int)(A_OF(a.chromeB) + (A_OF(b.chromeB) - A_OF(a.chromeB)) * t),
                                (int)(R_OF(a.chromeB) + (R_OF(b.chromeB) - R_OF(a.chromeB)) * t),
                                (int)(G_OF(a.chromeB) + (G_OF(b.chromeB) - G_OF(a.chromeB)) * t),
                                (int)(B_OF(a.chromeB) + (B_OF(b.chromeB) - B_OF(a.chromeB)) * t));
            g_th.line = ARGB((int)(A_OF(a.line) + (A_OF(b.line) - A_OF(a.line)) * t),
                             (int)(R_OF(a.line) + (R_OF(b.line) - R_OF(a.line)) * t),
                             (int)(G_OF(a.line) + (G_OF(b.line) - G_OF(a.line)) * t),
                             (int)(B_OF(a.line) + (B_OF(b.line) - B_OF(a.line)) * t));
            g_th.field = ARGB((int)(A_OF(a.field) + (A_OF(b.field) - A_OF(a.field)) * t),
                              (int)(R_OF(a.field) + (R_OF(b.field) - R_OF(a.field)) * t),
                              (int)(G_OF(a.field) + (G_OF(b.field) - G_OF(a.field)) * t),
                              (int)(B_OF(a.field) + (B_OF(b.field) - B_OF(a.field)) * t));
            g_th.hover = ARGB((int)(A_OF(a.hover) + (A_OF(b.hover) - A_OF(a.hover)) * t),
                              (int)(R_OF(a.hover) + (R_OF(b.hover) - R_OF(a.hover)) * t),
                              (int)(G_OF(a.hover) + (G_OF(b.hover) - G_OF(a.hover)) * t),
                              (int)(B_OF(a.hover) + (B_OF(b.hover) - B_OF(a.hover)) * t));
            g_th.knob = ARGB((int)(A_OF(a.knob) + (A_OF(b.knob) - A_OF(a.knob)) * t),
                             (int)(R_OF(a.knob) + (R_OF(b.knob) - R_OF(a.knob)) * t),
                             (int)(G_OF(a.knob) + (G_OF(b.knob) - G_OF(a.knob)) * t),
                             (int)(B_OF(a.knob) + (B_OF(b.knob) - B_OF(a.knob)) * t));
            g_th.groove = ARGB((int)(A_OF(a.groove) + (A_OF(b.groove) - A_OF(a.groove)) * t),
                               (int)(R_OF(a.groove) + (R_OF(b.groove) - R_OF(a.groove)) * t),
                               (int)(G_OF(a.groove) + (G_OF(b.groove) - G_OF(a.groove)) * t),
                               (int)(B_OF(a.groove) + (B_OF(b.groove) - B_OF(a.groove)) * t));
        }
        {
            int i;
            g_th.bgA = ARGB((int)(A_OF(g_thFrom.bgA) + (A_OF(g_thTo.bgA) - A_OF(g_thFrom.bgA)) * t),
                            (int)(R_OF(g_thFrom.bgA) + (R_OF(g_thTo.bgA) - R_OF(g_thFrom.bgA)) * t),
                            (int)(G_OF(g_thFrom.bgA) + (G_OF(g_thTo.bgA) - G_OF(g_thFrom.bgA)) * t),
                            (int)(B_OF(g_thFrom.bgA) + (B_OF(g_thTo.bgA) - B_OF(g_thFrom.bgA)) * t));
            g_th.bgB = ARGB((int)(A_OF(g_thFrom.bgB) + (A_OF(g_thTo.bgB) - A_OF(g_thFrom.bgB)) * t),
                            (int)(R_OF(g_thFrom.bgB) + (R_OF(g_thTo.bgB) - R_OF(g_thFrom.bgB)) * t),
                            (int)(G_OF(g_thFrom.bgB) + (G_OF(g_thTo.bgB) - G_OF(g_thFrom.bgB)) * t),
                            (int)(B_OF(g_thFrom.bgB) + (B_OF(g_thTo.bgB) - B_OF(g_thFrom.bgB)) * t));
            for (i = 0; i < 4; i++) {
                DWORD a = g_thFrom.blob[i], b = g_thTo.blob[i];
                g_th.blob[i] = ARGB((int)(A_OF(a) + (A_OF(b) - A_OF(a)) * t),
                                    (int)(R_OF(a) + (R_OF(b) - R_OF(a)) * t),
                                    (int)(G_OF(a) + (G_OF(b) - G_OF(a)) * t),
                                    (int)(B_OF(a) + (B_OF(b) - B_OF(a)) * t));
            }
        }
        g_accent = ARGB((int)(A_OF(g_accentFrom) + (A_OF(g_accentTo) - A_OF(g_accentFrom)) * t),
                        (int)(R_OF(g_accentFrom) + (R_OF(g_accentTo) - R_OF(g_accentFrom)) * t),
                        (int)(G_OF(g_accentFrom) + (G_OF(g_accentTo) - G_OF(g_accentFrom)) * t),
                        (int)(B_OF(g_accentFrom) + (B_OF(g_accentTo) - B_OF(g_accentFrom)) * t));
        g_bgDirty = TRUE;
        if (g_themeT >= 1000) KillTimer(hwnd, 7);
    }

    /* 背景：只在尺寸/主题变化时重算；局部重绘只搬脏区 */
    ComposeBackground(w, h, full ? NULL : &dirty);

    g_pclip = dirty;
    g_cl = dirty.left; g_ct = dirty.top; g_cr = dirty.right; g_cb = dirty.bottom;
    ClipApply(dirty);

    /* 滚动与过渡动画推进 */
    if (g_scroll != g_scrollTarget) {
        int d = g_scrollTarget - g_scroll;
        int step = d / 4;
        if (step == 0) step = (d > 0) ? 1 : -1;
        if (abs(d) < PX(3)) step = d;
        g_scroll += step;
        if (abs(g_scrollTarget - g_scroll) <= 1) g_scroll = g_scrollTarget;
    }
    if (g_tScroll != g_tScrollTarget) {
        int d = g_tScrollTarget - g_tScroll;
        int step = d / 4;
        if (step == 0) step = (d > 0) ? 1 : -1;
        if (abs(d) < PX(3)) step = d;
        g_tScroll += step;
        if (abs(g_tScrollTarget - g_tScroll) <= 1) g_tScroll = g_tScrollTarget;
    }
    if (g_pageT < 1000) {
        g_pageT += 70;
        if (g_pageT >= 1000) g_pageT = 1000;
        SetTimer(hwnd, 11, 16, NULL);
    }

    /* 命中区域只在整窗重绘时重建；局部重绘沿用上次的矩形（几何没变） */
    g_hotCollect = full;
    if (full || g_hotN <= 0) g_hotN = 0;

    {
        RECT contentRc = { SideWidth(), ChromeHeight(), w, h - PX(34) };
        PaintSidebar(RECT{ 0, 0, w, h });
        (void)contentRc;
    }
    PaintTitleBar(rc, hwnd);
    PaintContent(RECT{ SideWidth(), ChromeHeight(), w, h - PX(34) });
    PaintStatusBar(rc);
    if (g_modal) PaintModal(rc);

    BitBlt(hdc, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
           g_dc, dirty.left, dirty.top, SRCCOPY);
    g_hotCollect = TRUE;
    EndPaint(hwnd, &ps);
}

/* -------------------------------------------------------------- 悬停重绘 */
void HoverRepaint(HWND hwnd, int oldId, int newId)
{
    if (oldId == newId) return;
    (void)hwnd;
}

void ClampScroll(void)
{
    int maxScroll = g_contentH - g_viewH;
    if (maxScroll < 0) maxScroll = 0;
    if (g_scrollTarget > maxScroll) g_scrollTarget = maxScroll;
    if (g_scrollTarget < 0) g_scrollTarget = 0;
    if (g_scroll > maxScroll) g_scroll = maxScroll;
}
