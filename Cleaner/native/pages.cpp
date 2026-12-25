/* ============================================================================
 *  pages.cpp —— 简单模式 / 高级模式 / 指定清除 三个页面的绘制
 *  按钮的位置与含义沿用原 Electron 版：卡片左侧信息、右侧操作，底部状态条。
 * ==========================================================================*/
#include "app.h"

/* ---------------------------------------------------------------- 颜色组 */
static DWORD AdviceFg(int a)
{
    if (a == ADV_SAFE) return ARGB(255, 128, 224, 172);
    if (a == ADV_AVOID) return ARGB(255, 255, 132, 136);
    return ARGB(255, 255, 200, 124);
}

static DWORD RiskFg(int r)
{
    if (r == RISK_LOW) return ARGB(255, 128, 224, 172);
    if (r == RISK_MEDIUM) return ARGB(255, 255, 200, 124);
    return ARGB(255, 255, 132, 136);
}

static std::wstring AdviceText(int a)
{
    if (a == ADV_SAFE) return L"可清理";
    if (a == ADV_AVOID) return L"不建议清理";
    return L"建议确认";
}

static std::wstring RiskText(int r)
{
    if (r == RISK_LOW) return L"低风险";
    if (r == RISK_MEDIUM) return L"中风险";
    return L"高风险";
}

static DWORD Soft(DWORD c, int alpha)
{
    return ARGB(alpha, R_OF(c), G_OF(c), B_OF(c));
}

/* 小标题：11px 淡字，带字间距感的居中分隔 */
void SectionText(int x, int y, int w, const std::wstring &s, DWORD c)
{
    RECT r = { x, y, x + w, y + PX(18) };
    DrawStr(r, s, c, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

static void Panel(RECT r)
{
    GlassPanel(r, PX(16), g_th.panelT, g_th.panelB, g_th.panelEdge, TRUE, PX(16));
}

/* --------------------------------------------------------------- 结果面板 */
static int ResultCard(int x, int y, int w, const CleanResult &res, int mode)
{
    int pad = PX(20);
    int rows = (int)res.reports.size();
    int rowH = PX(34);
    int h = PX(46) + PX(52) + rows * rowH + (rows ? PX(8) : 0);
    int i, cy;

    /* 失败提示行的高度先算进底框，再画 Panel，避免卡片底边比内容短一截 */
    if (res.failed > 0) h += PX(26);
    {
        RECT card = { x, y, x + w, y + h };
        Panel(card);
    }

    DrawStr(RECT{ x + pad, y + PX(16), x + w - pad, y + PX(38) },
           mode == MODE_TARGET ? L"移入回收站完成" : L"清理完成",
           g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawStr(RECT{ x + w - PX(220), y + PX(16), x + w - pad, y + PX(38) },
           res.cleanedAt, g_th.sub2, fTiny, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    {
        std::wstring line = L"释放 " + FmtBytes(res.freed) + L"　·　" + FmtNum(res.files) + L" 个文件";
        DrawStr(RECT{ x + pad, y + PX(42), x + w - pad, y + PX(74) },
               line, g_th.text, fHero, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    cy = y + PX(84);
    for (i = 0; i < rows; i++) {
        const CleanReport &rep = res.reports[i];
        RECT rr = { x + pad, cy, x + w - PX(16), cy + rowH };
        RectFill(rr.left, rr.bottom - 1, rr.right - rr.left, 1, g_th.line);
        DrawStr(RECT{ rr.left, cy, rr.left + PX(200), cy + rowH }, rep.name,
               g_th.text, fSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawStr(RECT{ rr.left + PX(206), cy, rr.left + PX(420), cy + rowH },
               !rep.note.empty() ? rep.note : L"已完成",
               rep.note.empty() ? g_th.sub2 : ARGB(255, 255, 200, 124),
               fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawStr(RECT{ rr.right - PX(120), cy, rr.right, cy + rowH }, FmtBytes(rep.freed),
               g_th.text, fSmall, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        cy += rowH;
    }
    if (res.failed > 0) {
        std::wstring warn = L"有 " + std::to_wstring(res.failed) + L" 个文件因占用或无权限被跳过";
        DrawStr(RECT{ x + pad, cy + PX(4), x + w - pad, cy + PX(22) }, warn,
               ARGB(255, 255, 200, 124), fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    return h;
}

static int TrashCard(int x, int y, int w, const TrashResult &res)
{
    int pad = PX(20);
    int rows = (int)res.trashed.size();
    if (rows > 6) rows = 6;
    int h = PX(46) + PX(52) + rows * PX(32) + PX(12);
    int i, cy;

    /* 先算全（含“其余 N 个”和失败提示行）再封顶、再画底框 */
    if (res.moved > rows && rows > 0) h += PX(22);
    if (!res.failures.empty()) h += PX(28);
    if (h > PX(430)) h = PX(430);
    {
        RECT card = { x, y, x + w, y + h };
        Panel(card);
    }

    DrawStr(RECT{ x + pad, y + PX(16), x + w - pad, y + PX(38) }, L"移动完成",
           g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawStr(RECT{ x + pad, y + PX(42), x + w - pad, y + PX(74) },
           L"已移入回收站 " + std::to_wstring(res.moved) + L" 个目录　·　" + FmtBytes(res.totalSize),
           g_th.text, fHero, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    cy = y + PX(84);
    for (i = 0; i < rows; i++) {
        RectFill(x + pad, cy + PX(30), w - pad * 2, 1, g_th.line);
        DrawStr(RECT{ x + pad, cy, x + w - PX(150), cy + PX(30) },
               res.trashed[i].name, g_th.text, fSmall,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawStr(RECT{ x + w - PX(140), cy, x + w - pad, cy + PX(30) },
               FmtBytes(res.trashed[i].size), g_th.sub, fSmall,
               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        cy += PX(32);
    }
    if (res.moved > rows && rows > 0) {
        DrawStr(RECT{ x + pad, cy, x + w - pad, cy + PX(20) },
               L"…… 其余 " + std::to_wstring(res.moved - rows) + L" 个目录已移入回收站",
               g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        cy += PX(22);
    }
    if (!res.failures.empty()) {
        DrawStr(RECT{ x + pad, cy + PX(6), x + w - pad, cy + PX(26) },
               L"未能处理：" + std::to_wstring(res.failed) + L" 个目录（受保护、不在本层或已不存在）",
               ARGB(255, 255, 200, 124), fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    return h;
}

/* ============================================================ 简单模式 ==== */
int PageSimple(int x, int y, int w)
{
    int pad = PX(24);
    i64 total = 0, files = 0;
    std::vector<const CleanCategory *> safe;
    size_t i;

    for (i = 0; i < g_cats.size(); i++) {
        const CleanCategory &c = g_cats[i];
        if (c.safe && c.risk != RISK_HIGH && c.available && c.size > 0) {
            safe.push_back(&c);
            total += c.size;
            files += c.files;
        }
    }

    int heroH = PX(150);
    RECT hero = { x, y, x + w, y + heroH };
    Panel(hero);

    /* 左上：可安全清理的合计 */
    SectionText(x + pad, y + PX(18), w - pad * 2, L"可安全清理", g_th.sub);
    {
        std::wstring big = g_scanDone ? FmtBytes(total) : L"—";
        DrawStr(RECT{ x + pad, y + PX(34), x + w - PX(250), y + PX(88) },
               big, g_th.text, fHero, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    {
        std::wstring meta;
        if (g_scanning) meta = L"正在扫描磁盘，请稍候…";
        else if (!g_scanDone) meta = L"尚未扫描，建议先扫描一次";
        else if (safe.empty()) meta = L"很干净，没有可安全清理的内容";
        else meta = std::to_wstring(safe.size()) + L" 项可清理　·　" + FmtNum(files) + L" 个文件";
        DrawStr(RECT{ x + pad, y + PX(92), x + w - PX(250), y + PX(114) },
               meta, g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    /* 右侧：主操作 + 重新扫描 */
    {
        int bw = PX(186), right = x + w - pad;
        RECT pr = { right - bw, y + PX(36), right, y + PX(82) };
        RECT gr = { right - bw, y + PX(90), right, y + PX(126) };
        std::wstring label;
        BOOL en = TRUE;

        if (g_scanning)      { label = L"扫描中…";    en = FALSE; }
        else if (g_cleaning) { label = L"清理中…";    en = FALSE; }
        else if (g_tgtScanning || g_tgtTrashing) { label = L"其他任务进行中…"; en = FALSE; }
        else if (!g_scanDone) label = L"一键扫描";
        else if (total > 0)  label = L"清理推荐项 · " + FmtBytes(total);
        else                 { label = L"无需清理"; en = FALSE; }

        DrawButton(pr, ID_S_PRIMARY, label, BTN_PRIMARY, en);
        if (g_scanDone && !g_scanning) {
            DrawButton(gr, ID_S_RESCAN, g_cleaning ? L"清理中…" : L"重新扫描", BTN_GHOST, !g_cleaning);
        }
    }

    /* 进度条：只在忙时出现，占卡片底部 */
    if (g_scanning || g_cleaning) {
        int pct = g_scanning ? g_scanPct : g_cleanPct;
        const std::wstring &txt = g_scanning ? g_scanText : g_cleanText;
        RECT track = { x + pad, y + PX(120), x + w - pad, y + PX(126) };
        DrawProgressBar(track, pct, FALSE);
        DrawStr(RECT{ x + pad, y + PX(128), x + w - pad, y + PX(146) },
               txt, g_th.sub2, fTiny,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    /* 提示语：等价于原页面 hero 下方的 hint */
    {
        RECT hint = { x, y + heroH + PX(10), x + w, y + heroH + PX(40) };
        DrawStr(hint, L"只处理当前账号下可再生的临时文件与缓存；回收站、系统级目录需到高级模式逐项确认。",
               g_th.sub2, fTiny, DT_LEFT | DT_WORDBREAK);
    }

    /* 安全清理项面板 */
    int listTop = y + heroH + PX(50);
    int rowH = PX(62);
    int panelH = PX(50) + ((int)safe.size() > 0 ? (int)safe.size() * rowH : PX(62));
    RECT list = { x, listTop, x + w, listTop + panelH };
    Panel(list);

    DrawStr(RECT{ x + pad, listTop + PX(14), x + w - pad, listTop + PX(38) },
           L"安全清理项", g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawStr(RECT{ x + w - PX(160), listTop + PX(14), x + w - pad, listTop + PX(38) },
           safe.empty() ? L"" : (std::to_wstring(safe.size()) + L" 项"), g_th.sub2, fTiny,
           DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    if (safe.empty()) {
        DrawStr(RECT{ x + pad, listTop + PX(50), x + w - pad, listTop + PX(96) },
               g_scanDone ? L"这一类项目暂时没有可清理的内容。" : L"点击右上角「一键扫描」开始检查。",
               g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        size_t k;
        int cy = listTop + PX(48);
        for (k = 0; k < safe.size(); k++) {
            const CleanCategory *c = safe[k];
            RECT row = { x + pad, cy, x + w - pad, cy + rowH };
            if (k + 1 < safe.size())
                RectFill(row.left + PX(28), row.bottom - 1, row.right - row.left - PX(28), 1, g_th.line);

            /* 左侧勾标：表示该项会被一键清理 */
            {
                int cx = row.left + PX(8), cyy = cy + rowH / 2;
                CircleFill(cx + PX(9), cyy, PX(19), Soft(g_accent, 34));
                IconCheckMark(cx + PX(9), cyy, PX(19), ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
            }
            DrawStr(RECT{ row.left + PX(34), cy + PX(8), row.right - PX(150), cy + PX(30) },
                   c->name, g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawStr(RECT{ row.left + PX(34), cy + PX(32), row.right - PX(150), cy + PX(54) },
                   c->desc, g_th.sub2, fTiny,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            DrawStr(RECT{ row.right - PX(140), cy + PX(18), row.right, cy + PX(42) },
                   FmtBytes(c->size), g_th.text, fBold, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            cy += rowH;
        }
    }

    int cy = listTop + panelH + PX(16);
    if (g_hasResult && g_resultMode == MODE_SIMPLE && !g_result.reports.empty()) {
        cy += ResultCard(x, cy, w, g_result, MODE_SIMPLE);
    }
    return cy - y;
}

/* ============================================================ 高级模式 ==== */
int PageAdvanced(int x, int y, int w)
{
    int pad = PX(24);
    int top = y;

    /* 非管理员提示：直接对应原页面的 banner */
    if (!g_admin) {
        RECT bn = { x, top, x + w, top + PX(54) };
        Panel(bn);
        IconWarn(x + pad + PX(9), top + PX(27), PX(20), ARGB(255, 255, 190, 110));
        DrawStr(RECT{ x + pad + PX(30), top + PX(8), x + w - pad, top + PX(46) },
               L"当前不是管理员身份，Windows 临时目录、系统错误报告等项无法清理；需要时可在侧边栏提权重启。",
               ARGB(255, 255, 200, 140), fSmall, DT_LEFT | DT_VCENTER | DT_WORDBREAK);
        top += PX(54) + PX(14);
    }

    /* 顶部操作条：已选合计 + 全选 / 清理选中 */
    {
        i64 selSize = SelectedCategorySize();
        int selN = 0, i;
        RECT bar = { x, top, x + w, top + PX(72) };
        Panel(bar);

        for (i = 0; i < (int)g_cats.size(); i++)
            if (g_sel[i] && CategoryIsSelectable(i)) selN++;

        DrawStr(RECT{ x + pad, top + PX(12), x + w - PX(360), top + PX(38) },
               FmtBytes(selSize), g_th.text, fHero, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawStr(RECT{ x + pad, top + PX(44), x + w - PX(360), top + PX(64) },
               std::to_wstring(selN) + L" 项已选　·　共 " + std::to_wstring(g_cats.size()) + L" 类",
               g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        {
            int bh = PX(34);
            std::wstring allLabel = L"全选";
            std::wstring cleanLabel = g_cleaning ? L"清理中…" : L"清理选中项";
            int cw = ButtonWidth(cleanLabel, BTN_PRIMARY_SM);
            int aw = ButtonWidth(allLabel, BTN_GHOST_SM);
            int right = x + w - pad;

            RECT cr = { right - cw, top + PX(19), right, top + PX(19) + bh };
            RECT ar = { cr.left - PX(10) - aw, top + PX(19), cr.left - PX(10), top + PX(19) + bh };

            DrawButton(cr, ID_A_CLEAN, cleanLabel, BTN_PRIMARY_SM,
                       (selN > 0 && selSize > 0 && !g_cleaning && !g_scanning) ? TRUE : FALSE);
            DrawButton(ar, ID_A_SELECTALL, allLabel, BTN_GHOST_SM, (g_scanning || g_cleaning) ? FALSE : TRUE);
        }

        if (g_cleaning) {
            DrawStr(RECT{ x + pad, top + PX(64), x + w - PX(360), top + PX(70) },
                   L"", g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        top += PX(72) + PX(14);
    }

    /* 进度：占用一条细带 + 文案 */
    if (g_scanning || g_cleaning) {
        int pct = g_scanning ? g_scanPct : g_cleanPct;
        RECT track = { x, top, x + w, top + PX(6) };
        DrawProgressBar(track, pct, TRUE);
        DrawStr(RECT{ x, top + PX(10), x + w, top + PX(30) },
               g_scanning ? g_scanText : g_cleanText, g_th.sub2, fTiny,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        top += PX(36);
    }

    /* 分类卡片 */
    {
        size_t i;
        for (i = 0; i < g_cats.size(); i++) {
            const CleanCategory &c = g_cats[i];
            int cardH = PX(106);
            RECT card = { x, top, x + w, top + cardH };
            BOOL selectable = CategoryIsSelectable((int)i);
            BOOL checked = g_sel[(int)i];
            DWORD nameFg = selectable ? g_th.text : g_th.sub;

            Panel(card);
            if (checked && selectable) {
                RRFill(card, PX(16), ARGB(16, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)),
                       ARGB(8, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
                RRStroke(card, PX(16), 1, Soft(g_accent, 90));
            }

            /* 卡片整体可点，复选框绘制时不单独登记 */
            DrawCheck(RECT{ x + pad, top + PX(22), x + pad + PX(20), top + PX(42) },
                      ID_A_CAT0 + (int)i, checked, selectable);
            HotAdd(ID_A_CAT0 + (int)i, card);

            DrawStr(RECT{ x + PX(58), top + PX(16), x + w - PX(300), top + PX(40) },
                   c.name, nameFg, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            {
                int px = x + PX(58) + TextWidth(c.name, fBold) + PX(10);
                int py = top + PX(20);
                if (px < x + w - PX(280)) px += DrawPill(px, py, RiskText(c.risk), RiskFg(c.risk), Soft(RiskFg(c.risk), 30), Soft(RiskFg(c.risk), 60)) + PX(6);
                if (c.requiresAdmin && px < x + w - PX(230))
                    px += DrawPill(px, py, L"需管理员", ARGB(255, 255, 196, 140),
                                   ARGB(30, 255, 196, 140), ARGB(70, 255, 196, 140)) + PX(6);
            }

            DrawStr(RECT{ x + PX(58), top + PX(44), x + w - PX(120), top + PX(64) },
                   c.desc, g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            if (c.available) {
                std::wstring sizeStr = FmtBytes(c.size);
                int sw = TextWidth(sizeStr, fBold);
                DrawStr(RECT{ x + PX(58), top + PX(64), x + PX(58) + sw + PX(6), top + PX(84) },
                       sizeStr, g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                /* 回收站只统计占用大小，不显示文件数量 */
                if (c.id != L"recycle-bin")
                    DrawStr(RECT{ x + PX(58) + sw + PX(12), top + PX(64), x + w - PX(120), top + PX(84) },
                           L"· " + FmtNum(c.files) + L" 个文件", g_th.sub2, fTiny,
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            } else {
                DrawStr(RECT{ x + PX(58), top + PX(64), x + w - PX(120), top + PX(84) },
                       c.requiresAdmin && !g_admin ? L"需要管理员权限才能读取" : L"未发现可清理内容",
                       g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }

            /* 第二个路径目标：给出具体路径，便于确认 */
            {
                std::wstring pathText;
                if (!c.targets.empty()) {
                    pathText = c.targets[0].path;
                    if (c.targets.size() > 1 && c.id != L"browser-cache")
                        pathText += L"  等 " + std::to_wstring(c.targets.size()) + L" 个位置";
                    if (c.id == L"browser-cache")
                        pathText = std::to_wstring(c.targets.size()) + L" 个缓存位置（Chrome / Edge / 360 / QQ / Firefox / Opera 等）";
                    /* 子项超过统计上限时明确标出来，免得用户以为数字是所有占用 */
                    if (c.truncated) pathText += L"　·　统计已截断，实际占用更大";
                }
                IconFolder(x + PX(58), top + PX(88), PX(13), g_th.sub2);
                DrawStr(RECT{ x + PX(76), top + PX(86), x + w - PX(120), top + PX(104) },
                       pathText, g_th.sub2, fTiny,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_PATH_ELLIPSIS);
            }

            /* 右侧：打开目录 */
            {
                RECT ob = { x + w - pad - PX(44), top + PX(36), x + w - pad, top + PX(72) };
                RRFill(ob, PX(10), g_hover == ID_A_OPEN0 + (int)i ? ARGB(64, 255, 255, 255) : ARGB(30, 255, 255, 255),
                       ARGB(16, 255, 255, 255));
                RRStroke(ob, PX(10), 1, g_th.line);
                IconOpen(ob.left + PX(10), ob.top + PX(8), PX(18), g_th.sub);
                HotAdd(ID_A_OPEN0 + (int)i, ob);
            }
            top += cardH + PX(12);
        }
    }

    /* 结果 */
    if (g_hasResult && g_resultMode == MODE_ADVANCED && !g_result.reports.empty()) {
        top += ResultCard(x, top, w, g_result, MODE_ADVANCED);
    }
    return top - y;
}

/* ========================================================== 指定清除 ==== */
static void DrawTab(RECT r, int id, const std::wstring &label, const std::wstring &meta, BOOL active)
{
    BOOL hov = (g_hover == id);
    DWORD fg = active ? g_th.text : (hov ? g_th.text : g_th.sub);

    RRFill(r, PX(12), active ? ARGB(46, 255, 255, 255) : (hov ? ARGB(34, 255, 255, 255) : ARGB(20, 255, 255, 255)),
           active ? ARGB(30, 255, 255, 255) : ARGB(10, 255, 255, 255));
    RRStroke(r, PX(12), 1, active ? Soft(g_accent, 110) : g_th.line);
    DrawStr(RECT{ r.left + PX(12), r.top + PX(7), r.right - PX(12), r.top + PX(29) },
           label, fg, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    DrawStr(RECT{ r.left + PX(12), r.top + PX(29), r.right - PX(12), r.top + PX(47) },
           meta, active ? g_th.sub : g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (active) {
        RECT bar = { r.left + PX(12), r.bottom - PX(3), r.right - PX(12), r.bottom - PX(1) };
        RRFill(bar, PX(1), Soft(g_accent, 210), Soft(g_accent, 210));
    }
    HotAdd(id, r);
}

int PageTarget(int x, int y, int w, int availH)
{
    int pad = PX(20);
    int top = y;
    int i;
    DirRoot *root = ActiveRoot();
    std::vector<DirEntry *> rows;

    /* 四个根目录的标签页 */
    {
        int gap = PX(10);
        int tw = (w - gap * 3) / 4;
        for (i = 0; i < 4; i++) {
            RECT tr = { x + i * (tw + gap), top, x + i * (tw + gap) + tw, top + PX(52) };
            std::wstring label, meta;
            BOOL active = FALSE;
            if (i < (int)g_roots.size()) {
                label = g_roots[i].label;
                meta = !g_roots[i].error.empty() ? L"无法读取" : std::to_wstring(g_roots[i].entries.size()) + L" 个子目录";
                active = (g_roots[i].scope == g_activeScope);
            } else {
                static const wchar_t *labels[4] = { L"主目录", L"AppData\\Local", L"AppData\\LocalLow", L"AppData\\Roaming" };
                label = labels[i];
                meta = g_tgtScanning ? L"读取中…" : L"未扫描";
                active = FALSE;
            }
            DrawTab(tr, ID_T_TAB0 + i, label, meta, active);
        }
        top += PX(52) + PX(14);
    }

    /* 当前根信息 + 操作 */
    {
        RECT bar = { x, top, x + w, top + PX(84) };
        Panel(bar);

        DrawStr(RECT{ x + pad, top + PX(12), x + PX(76), top + PX(34) },
               L"当前根", g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawStr(RECT{ x + PX(76), top + PX(10), x + w - PX(400), top + PX(36) },
               (root && !root->dir.empty()) ? root->dir : g_tgtBase, g_th.text, fBold,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_END_ELLIPSIS);

        {
            std::wstring meta;
            if (!g_tgtScanDone) meta = L"扫描后将列出该目录下的全部子目录，并标注风险与处理建议。";
            else if (root && !root->error.empty()) meta = root->error;
            else meta = L"共 " + std::to_wstring(root ? root->entries.size() : 0) + L" 个子目录　·　" +
                        (g_tgtScannedAt.empty() ? L"未扫描" : L"扫描于 " + g_tgtScannedAt);
            DrawStr(RECT{ x + pad, top + PX(52), x + w - PX(400), top + PX(72) },
                   meta, g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        {
            int bh = PX(32), right = x + w - pad;
            std::wstring scanLabel = g_tgtScanning ? L"扫描中…" : (g_tgtScanDone ? L"重新扫描" : L"开始扫描");
            int sw2 = ButtonWidth(scanLabel, BTN_PRIMARY_SM);
            int ow = ButtonWidth(L"打开目录", BTN_GHOST_SM);
            int sow = ButtonWidth(L"按大小排序", BTN_GHOST_SM);

            RECT sr = { right - sw2, top + PX(26), right, top + PX(26) + bh };
            RECT orr = { sr.left - PX(8) - ow, top + PX(26), sr.left - PX(8), top + PX(26) + bh };
            RECT sortR = { orr.left - PX(8) - sow, top + PX(26), orr.left - PX(8), top + PX(26) + bh };

            DrawButton(sr, ID_T_SCAN, scanLabel, BTN_PRIMARY_SM,
                       (g_tgtScanning || g_tgtTrashing || g_scanning || g_cleaning) ? FALSE : TRUE);
            DrawButton(orr, ID_T_OPENBASE, L"打开目录", BTN_GHOST_SM,
                       (root && !root->dir.empty()) ? TRUE : FALSE);
            DrawButton(sortR, ID_T_SORT, g_sortSize ? L"按名称排序" : L"按大小排序", BTN_GHOST_SM,
                       g_tgtScanDone ? TRUE : FALSE);
        }
        top += PX(84) + PX(12);
    }

    /* 进度 */
    if (g_tgtScanning || g_tgtTrashing) {
        RECT track = { x, top, x + w, top + PX(6) };
        DrawProgressBar(track, g_tgtPct, TRUE);
        DrawStr(RECT{ x, top + PX(10), x + w, top + PX(30) },
               g_tgtText, g_th.sub2, fTiny,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        top += PX(36);
    }

    /* 风险提示块 */
    {
        RECT wn = { x, top, x + w, top + PX(70) };
        DWORD warn = ARGB(255, 255, 196, 130);
        Panel(wn);
        IconWarn(x + pad + PX(8), top + PX(34), PX(18), warn);
        DrawStr(RECT{ x + pad + PX(26), top + PX(10), x + w - pad, top + PX(32) },
               L"只处理当前目录的「直接子目录」", g_th.text, fBold,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawStr(RECT{ x + pad + PX(26), top + PX(32), x + w - pad, top + PX(64) },
               L"受保护的个人文件夹、OneDrive 与映射表中标记为不建议清理的目录会自动跳过；被程序占用的目录可能失败。",
               g_th.sub, fTiny, DT_LEFT | DT_VCENTER | DT_WORDBREAK);
        top += PX(70) + PX(12);
    }

    /* 选择汇总 + 三个操作 */
    {
        std::vector<std::wstring> *sel = ScopeSelection(g_activeScope);
        i64 selSize = 0;
        if (root) {
            for (i = 0; i < (int)root->entries.size(); i++) {
                if (sel->size() == 0) break;
                for (size_t k = 0; k < sel->size(); k++)
                    if ((*sel)[k] == root->entries[i].name) { selSize += root->entries[i].size; break; }
            }
        }
        RECT bar = { x, top, x + w, top + PX(70) };
        Panel(bar);
        DrawStr(RECT{ x + pad, top + PX(12), x + w - PX(360), top + PX(38) },
               L"已选 " + std::to_wstring(sel ? sel->size() : 0) + L" 项　·　" + FmtBytes(selSize),
               g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawStr(RECT{ x + pad, top + PX(40), x + w - PX(360), top + PX(58) },
               L"选中项会连同其内部全部内容一起移入回收站，可随时还原。",
               g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        {
            int bh = PX(32), right = x + w - pad;
            std::wstring trashLabel = g_tgtTrashing ? L"处理中…" : L"移入回收站";
            int tw2 = ButtonWidth(trashLabel, BTN_DANGER_SM);
            int cw = ButtonWidth(L"清空选择", BTN_GHOST_SM);
            int aw = ButtonWidth(L"全选", BTN_GHOST_SM);
            int count = sel ? (int)sel->size() : 0;
            BOOL canTrash = (count > 0 && !g_tgtTrashing && !g_tgtScanning && !g_scanning && !g_cleaning);

            RECT tr = { right - tw2, top + PX(19), right, top + PX(19) + bh };
            RECT cr = { tr.left - PX(8) - cw, top + PX(19), tr.left - PX(8), top + PX(19) + bh };
            RECT ar = { cr.left - PX(8) - aw, top + PX(19), cr.left - PX(8), top + PX(19) + bh };

            DrawButton(tr, ID_T_TRASH, trashLabel, BTN_DANGER_SM, canTrash);
            DrawButton(cr, ID_T_CLEAR, L"清空选择", BTN_GHOST_SM, count > 0);
            DrawButton(ar, ID_T_SELECTALL, L"全选", BTN_GHOST_SM,
                       (g_tgtScanDone && !g_scanning && !g_cleaning) ? TRUE : FALSE);
        }
        top += PX(70) + PX(12);
    }

    /* 搜索框 */
    {
        RECT fld = { x, top, x + w, top + PX(44) };
        BOOL focus = g_searchFocus;
        RRFill(fld, PX(12), g_th.field, g_th.field);
        RRStroke(fld, PX(12), 1, focus ? Soft(g_accent, 150) : g_th.line);
        IconSearch(fld.left + PX(16), fld.top + PX(12), PX(18), g_th.sub2);
        {
            RECT tr = { fld.left + PX(44), fld.top + PX(6), fld.right - PX(70), fld.top + PX(38) };
            std::wstring shown = g_query;
            if (shown.empty()) {
                DrawStr(tr, L"搜索目录名、说明或风险标签", g_th.sub2, fSmall,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            } else {
                DrawStr(tr, shown, g_th.text, fSmall,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
            if (focus) {
                int caretX = fld.left + PX(44) + TextWidth(shown, fSmall) + 1;
                if (caretX > fld.right - PX(70)) caretX = fld.right - PX(70);
                RectFill(caretX, fld.top + PX(12), PX(1) + 1, PX(20), Soft(g_accent, 230));
            }
        }
        if (!g_query.empty()) {
            RECT clr = { fld.right - PX(40), fld.top + PX(10), fld.right - PX(12), fld.top + PX(38) };
            if (g_hover == ID_T_SEARCHCLR) RRFill(clr, PX(8), ARGB(44, 255, 255, 255), ARGB(44, 255, 255, 255));
            StrokeLine(clr.left + PX(8), clr.top + PX(7), clr.right - PX(8), clr.bottom - PX(7), PX(1) + 1, g_th.sub);
            StrokeLine(clr.right - PX(8), clr.top + PX(7), clr.left + PX(8), clr.bottom - PX(7), PX(1) + 1, g_th.sub);
            HotAdd(ID_T_SEARCHCLR, clr);
        }
        HotAdd(ID_T_SEARCH, fld);
        top += PX(44) + PX(12);
    }

    /* 列表：固定视口 + 内部滚动 */
    {
        int listTop = top;
        int listBottom = y + availH - PX(8);
        int listH = listBottom - listTop;
        RECT savedClip = g_pclip;
        std::vector<std::wstring> *sel = ScopeSelection(g_activeScope);
        size_t k;

        if (listH < PX(110)) listH = PX(110);
        listBottom = listTop + listH;

        g_tListH = listH;
        g_tContentH = 0;
        g_rowNames.clear();
        g_rowScopes.clear();

        {
            RECT area = { x, listTop, x + w, listBottom };
            g_pclip = RcIsect(g_pclip, area);
        }
        ClipApply(g_pclip);
        {
            RECT box = { x, listTop, x + w, listBottom };
            Panel(box);
        }

        if (!g_tgtScanDone) {
            DrawStr(RECT{ x, listTop, x + w, listBottom },
                   g_tgtScanning ? L"正在读取目录，稍候…" : L"点击「开始扫描」列出可清理的子目录。",
                   g_th.sub, fSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (root && root->entries.empty()) {
            DrawStr(RECT{ x, listTop, x + w, listBottom },
                   root->error.empty() ? L"该根目录下没有子目录。" : root->error,
                   g_th.sub, fSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            rows = VisibleEntries();
            if (rows.empty()) {
                DrawStr(RECT{ x, listTop, x + w, listBottom },
                       L"没有匹配「" + g_query + L"」的目录。", g_th.sub, fSmall,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            } else {
                int rowH = PX(86);
                int contentH = (int)rows.size() * rowH + PX(10) +
                               ((int)rows.size() > g_rowLimit ? PX(28) : 0);
                int maxScroll = contentH - listH;
                if (maxScroll < 0) maxScroll = 0;
                if (g_tScrollTarget > maxScroll) g_tScrollTarget = maxScroll;
                if (g_tScrollTarget < 0) g_tScrollTarget = 0;
                if (g_tScroll > maxScroll) g_tScroll = maxScroll;
                g_tContentH = contentH;

                for (k = 0; k < rows.size(); k++) {
                    DirEntry *e = rows[k];
                    int cy = listTop + PX(5) + (int)k * rowH - g_tScroll;
                    RECT row = { x + PX(8), cy, x + w - PX(8), cy + rowH };
                    BOOL checked = FALSE;
                    BOOL vis = (cy + rowH > listTop && cy < listBottom);
                    for (size_t j = 0; j < sel->size(); j++)
                        if ((*sel)[j] == e->name) { checked = TRUE; break; }

                    if (k + 1 < rows.size())
                        RectFill(x + PX(20), row.bottom - 1, w - PX(40), 1, g_th.line);

                    if (k < (size_t)g_rowLimit) {
                        DrawCheck(RECT{ x + pad, cy + PX(16), x + pad + PX(20), cy + PX(36) },
                                  ID_T_ROW_CHECK + (int)k, checked, e->blocked ? FALSE : TRUE);
                        if (vis) HotAdd(ID_T_ROW_CHECK + (int)k, row);
                        g_rowNames.push_back(e->name);
                        g_rowScopes.push_back(g_activeScope);
                    } else if (checked) {
                        /* 选择残留但该行没有复选框：不显示为已选，worker 端另有兜底校验 */
                    }

                    /* 标题 + 状态标签 */
                    {
                        int tx = x + pad + PX(32);
                        int ty = cy + PX(12);
                        int tw2 = x + w - PX(230) - tx;
                        std::wstring title = e->displayName.empty() ? e->name : e->displayName;
                        int nameW;
                        DrawStr(RECT{ tx, ty, tx + tw2, ty + PX(22) }, title,
                               e->blocked ? g_th.sub : g_th.text, fBold,
                               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                        nameW = TextWidth(title, fBold);
                        if (nameW > tw2) nameW = tw2;
                        {
                            int px = tx + nameW + PX(10), py = ty + PX(1);
                            DWORD advFg = AdviceFg(e->advice);
                            if (!e->mapped && e->risk != RK_PROTECTED) {
                                if (px < x + w - PX(240))
                                    px += DrawPill(px, py, L"未收录", ARGB(255, 190, 194, 205),
                                                   ARGB(26, 190, 194, 205), ARGB(50, 255, 255, 255)) + PX(6);
                            } else {
                                if (px < x + w - PX(260))
                                    px += DrawPill(px, py, AdviceText(e->advice), advFg,
                                                   Soft(advFg, 26), Soft(advFg, 52)) + PX(6);
                            }
                            if (e->risk == RK_PROTECTED) {
                                if (px < x + w - PX(240))
                                    px += DrawPill(px, py, L"受保护", ARGB(255, 200, 176, 255),
                                                   ARGB(28, 200, 176, 255), ARGB(56, 200, 176, 255)) + PX(6);
                            } else if (e->risk == RK_SENSITIVE) {
                                if (px < x + w - PX(240))
                                    px += DrawPill(px, py, L"敏感", ARGB(255, 255, 160, 160),
                                                   ARGB(28, 255, 160, 160), ARGB(56, 255, 160, 160)) + PX(6);
                            } else if (e->risk == RK_CAUTION) {
                                if (px < x + w - PX(240))
                                    px += DrawPill(px, py, L"谨慎", ARGB(255, 255, 200, 140),
                                                   ARGB(26, 255, 200, 140), ARGB(52, 255, 200, 140)) + PX(6);
                            }
                        }
                        /* 说明 */
                        {
                            std::wstring desc = e->description;
                            if (desc.empty()) desc = e->reason.empty() ? L"目录映射表里没有这个目录的说明，请自行确认。" : e->reason;
                            DrawStr(RECT{ tx, cy + PX(34), x + w - PX(230), cy + PX(54) },
                                   desc, g_th.sub, fSmall,
                                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                        }
                        /* 原始目录名 + 时间 */
                        {
                            std::wstring line = L"\\" + e->name;
                            if (!e->category.empty()) line += L"　·　" + e->category;
                            if (!e->type.empty() && e->type != e->category) line += L"　·　" + e->type;
                            DrawStr(RECT{ tx, cy + PX(58), x + w - PX(230), cy + PX(76) },
                                   line, g_th.sub2, fTiny,
                                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                        }
                    }

                    /* 右侧：大小 / 时间 / 打开 */
                    {
                        std::wstring sz = e->sized ? FmtBytes(e->size) : (e->blocked ? L"—" : L"待统计");
                        if (e->sized && e->truncated) sz += L"（截断）";
                        DrawStr(RECT{ x + w - PX(214), cy + PX(14), x + w - PX(52), cy + PX(36) },
                               sz, e->blocked ? g_th.sub2 : g_th.text, fBold,
                               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                        DrawStr(RECT{ x + w - PX(214), cy + PX(40), x + w - PX(52), cy + PX(58) },
                               e->mtime, g_th.sub2, fTiny,
                               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                        {
                            RECT ob = { x + w - PX(46), cy + PX(28), x + w - PX(16), cy + PX(58) };
                            if (g_hover == ID_T_ROW_OPEN + (int)k || g_hover == ID_T_ROW_CHECK + (int)k)
                                RRFill(ob, PX(8), ARGB(40, 255, 255, 255), ARGB(40, 255, 255, 255));
                            IconOpen(ob.left + PX(7), ob.top + PX(8), PX(16), g_th.sub);
                            if (vis) HotAdd(ID_T_ROW_OPEN + (int)k, ob);
                        }
                    }
                }

                if ((int)rows.size() > g_rowLimit) {
                    int hy = listTop + PX(5) + (int)rows.size() * rowH - g_tScroll;
                    DrawStr(RECT{ x + pad, hy + PX(2), x + w - pad, hy + PX(26) },
                           L"仅前 " + std::to_wstring(g_rowLimit) +
                           L" 项可勾选；其余请用搜索缩小范围后再选。",
                           g_th.sub2, fTiny, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                }

                if (g_hasTrashResult && g_trashResult.scope == g_activeScope) {
                    int cy = listTop + PX(5) + (int)rows.size() * rowH - g_tScroll + PX(12);
                    TrashCard(x, cy, w, g_trashResult);
                }
            }
        }

        g_pclip = savedClip;
        ClipApply(savedClip);

        /* 列表内部滚动条 */
        if (g_tContentH > g_tListH + PX(4)) {
            int trackTop = listTop + PX(4);
            int trackH = listH - PX(8);
            int thumbH, travel, thumbY;
            if (trackH < PX(20)) trackH = PX(20);
            thumbH = (int)((float)trackH * (float)g_tListH / (float)g_tContentH);
            if (thumbH < PX(36)) thumbH = PX(36);
            travel = trackH - thumbH;
            thumbY = trackTop + (travel > 0 && g_tContentH > g_tListH
                       ? (int)((float)travel * (float)g_tScroll / (float)(g_tContentH - g_tListH)) : 0);
            RRFill(RECT{ x + w - PX(9), trackTop, x + w - PX(6), trackTop + trackH }, PX(2),
                   ARGB(18, 255, 255, 255), ARGB(18, 255, 255, 255));
            RRFill(RECT{ x + w - PX(9), thumbY, x + w - PX(6), thumbY + thumbH }, PX(2),
                   ARGB(110, 255, 255, 255), ARGB(110, 255, 255, 255));
        }
    }

    return availH - PX(28);
}
