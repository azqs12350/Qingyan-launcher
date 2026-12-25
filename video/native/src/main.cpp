// 窗口与交互：无边框玻璃窗口、自绘控件点击、编辑框输入、弹窗、设置持久化
#include "app.h"
#include "json.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <stdio.h>
#include <fstream>
#include <sstream>

#define WM_APP_EVENT (WM_APP + 1)

static BOOL g_tracking = FALSE;
int  g_confirmAction = 0;             // 1 = 关闭 Chrome 后扫描 Cookie / 2 = 退出 / 3 = 选择 cookies.txt
static int  g_fadeAlpha = 0;
static UINT g_timerCaret = 0, g_timerAnim = 0, g_timerFade = 0;

// ------------------------------------------------------------------ 日志

void logAppend(const std::wstring &text, int kind)
{
    LogLine l;
    l.text = text;
    l.kind = kind;
    g_log.push_back(l);
    if (g_log.size() > 3000) {
        g_log.erase(g_log.begin(), g_log.begin() + 1500);
        logFollowTail();   /* 旧日志被裁掉后扁平下标会错位，选区直接清掉并恢复跟随 */
    }
    if (g_logAutoScroll) g_logScroll = 0;
    else g_logScroll += logWrapRows(l.text);   /* 按折行后的实际行数补偿，视图才能停在原处 */
}

static Edit *editById(int id)
{
    if (id == ID_ED_URL) return &g_edUrl;
    if (id == ID_ED_OUT) return &g_edOut;
    if (id == ID_ED_W) return &g_edW;
    if (id == ID_ED_H) return &g_edH;
    return NULL;
}

static int g_dragEdit = 0;   /* 正在按住鼠标拖选的输入框 ID */

void statusSet(const std::wstring &text) { g_statusText = text; }
void progressSet(double pct, const std::wstring &label)
{
    g_progress = pct;
    wchar_t b[256];
    swprintf(b, 256, L"[%ls] %.1f%%", label.c_str(), pct);
    g_statusText = b;
}

// ------------------------------------------------------------------ 设置

static std::wstring settingsPath(void)
{
    wchar_t buf[MAX_PATH] = {0};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH)) return std::wstring();
    return pathJoin(std::wstring(buf), L"LightningDownload\\settings.json");
}

void loadAppSettings(void)
{
    std::wstring dir = pathJoin(appDir(), L"downloads");
    ensureDir(dir);
    g_outDir = dir;
    g_edUrl.kind = ED_URLS;
    g_edUrl.multiline = TRUE;
    g_edUrl.placeholder = L"粘贴视频链接，每行一个（支持批量）";
    g_edOut.kind = ED_TEXT;
    g_edOut.placeholder = L"下载目录";
    g_edW.kind = ED_NUM;
    g_edW.maxLen = 5;
    g_edW.placeholder = L"340";
    g_edH.kind = ED_NUM;
    g_edH.maxLen = 5;
    g_edH.placeholder = L"185";
    g_edW.text = L"340";
    g_edH.text = L"185";
    g_edOut.text = dir;

    std::wstring sp = settingsPath();
    if (sp.empty() || !pathExists(sp)) return;
    bool ok = false;
    qy::Json j = qy::Json::parse(toUtf8(readTextFile(sp)), &ok);
    if (!ok) return;
    g_platform = (int)j.numAt("platform", 0);
    if (g_platform < 0 || g_platform > 4) g_platform = 0;
    g_qualityIdx = (int)j.numAt("quality", 0);
    if (g_qualityIdx < 0 || g_qualityIdx > 5) g_qualityIdx = 0;
    g_threadsIdx = (int)j.numAt("threads", 3);
    if (g_threadsIdx < 0 || g_threadsIdx > 5) g_threadsIdx = 3;
    g_subs = j.boolAt("subs", true) ? TRUE : FALSE;
    g_images = j.boolAt("images", true) ? TRUE : FALSE;
    std::wstring od = toWide(j.strAt("outDir"));
    if (!od.empty() && pathExists(od)) {
        g_outDir = od;
        g_edOut.text = od;
    }
    int w = (int)j.numAt("imgW", 340);
    int h = (int)j.numAt("imgH", 185);
    if (w < 1) w = 340;
    if (h < 1) h = 185;
    wchar_t b[16];
    swprintf(b, 16, L"%d", w);
    g_edW.text = b;
    swprintf(b, 16, L"%d", h);
    g_edH.text = b;
}

static std::wstring trimSpace(const std::wstring &s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) b--;
    return s.substr(a, b - a);
}

void saveAppSettings(void)
{
    std::wstring sp = settingsPath();
    if (sp.empty()) return;
    ensureDir(dirOf(sp));
    qy::Json j = qy::Json::object();
    j.set("platform", qy::Json((int)g_platform));
    j.set("quality", qy::Json((int)g_qualityIdx));
    j.set("threads", qy::Json((int)g_threadsIdx));
    j.set("subs", qy::Json(g_subs != 0));
    j.set("images", qy::Json(g_images != 0));
    j.set("outDir", qy::Json(toUtf8(trimSpace(g_edOut.text))));
    j.set("imgW", qy::Json(_wtoi(g_edW.text.c_str())));
    j.set("imgH", qy::Json(_wtoi(g_edH.text.c_str())));
    std::string text = j.dump();
    std::ofstream out(toUtf8(sp), std::ios::binary | std::ios::trunc);
    if (out) out << text;
}

/* 输入框里的目录才是用户当前意图：失焦/点下载时同步到 g_outDir。
   只接受已存在的目录，或“绝对路径且父目录已存在”时自动新建；其余（相对路径/乱码/不存在的盘）恢复为当前有效目录 */
static bool isAbsDirPath(const std::wstring &p)
{
    if (p.size() >= 3 && iswalpha(p[0]) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return true;
    return p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\';
}

static std::wstring syncOutDir(void)
{
    std::wstring typed = trimSpace(g_edOut.text);
    /* 去掉末尾多余的反斜杠（保留 "E:\" 这种盘符根）：否则 dirOf("E:\新目录\") 会得到
       "E:\新目录" 自己当父目录去判断，必然不存在而被误拒 */
    while (typed.size() > 3 && (typed.back() == L'\\' || typed.back() == L'/')) typed.pop_back();
    if (!typed.empty() && typed != g_outDir) {
        bool accepted = false;
        DWORD attr = GetFileAttributesW(typed.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            accepted = true;
        } else if (attr == INVALID_FILE_ATTRIBUTES && isAbsDirPath(typed)) {
            std::wstring parent = dirOf(typed);
            DWORD pa = GetFileAttributesW(parent.c_str());
            if (pa != INVALID_FILE_ATTRIBUTES && (pa & FILE_ATTRIBUTE_DIRECTORY)) {
                CreateDirectoryW(typed.c_str(), NULL);
                accepted = pathExists(typed);
            }
        }
        if (accepted) {
            g_outDir = typed;
            g_edOut.text = typed;
        } else {
            g_edOut.text = g_outDir;
            g_edOut.caret = (int)g_edOut.text.size();
            g_edOut.anchor = -1;
            g_edOut.scroll = 0;
        }
    }
    return g_outDir;
}

// ------------------------------------------------------------------ 提示气泡（用弹窗承载）

static void toastConfirmCookie(void)
{
    g_modal.type = 3;
    g_modal.title = L"导入 Cookie 前请关闭 Chrome";
    g_modal.sub = L"避免 Cookie 数据库被锁定";
    g_modal.icon = 2;
    g_modal.twoButtons = TRUE;
    g_modal.lines.clear();
    g_modal.lines.push_back({ L"为避免 Cookie 数据库被锁定，需要先关闭所有 Chrome 浏览器窗口。", LK_LINE });
    g_modal.lines.push_back({ L"继续后会自动结束 chrome.exe 进程，再解密读取 Cookie。", LK_DIM });
    g_modal.lines.push_back({ L"", LK_DIM });
    g_modal.lines.push_back({ L"（只读取，不上传；已经导入过的 Cookie 也可直接沿用）", LK_DIM });
    g_confirmAction = 1;
    g_modal.yesLabel = L"继续";
    g_modal.noLabel = L"取消";
    modalOpen(3);
}

static void toastConfirmExit(void)
{
    g_modal.type = 3;
    g_modal.title = L"正在下载，确定退出？";
    g_modal.sub = L"退出会中断当前下载任务";
    g_modal.icon = 2;
    g_modal.twoButtons = TRUE;
    g_modal.lines.clear();
    g_modal.lines.push_back({ L"当前还有下载任务在进行，直接退出会中断下载。", LK_WARN });
    g_modal.lines.push_back({ L"已下载的分块会被丢弃，未完成文件不会保留。", LK_DIM });
    g_modal.lines.push_back({ L"", LK_DIM });
    g_modal.lines.push_back({ L"建议先点「停止」，等任务结束后再关闭窗口。", LK_LINE });
    g_confirmAction = 2;
    g_modal.yesLabel = L"继续";
    g_modal.noLabel = L"取消";
    modalOpen(3);
}

// ------------------------------------------------------------------ 命令

static void openFolder(const std::wstring &dir)
{
    if (dir.empty()) return;
    ensureDir(dir);
    ShellExecuteW(NULL, L"open", dir.c_str(), NULL, NULL, SW_SHOWNORMAL);
}

static void pickFolder(void)
{
    BROWSEINFOW bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.lpszTitle = L"选择下载目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t path[MAX_PATH * 2] = {0};
    if (SHGetPathFromIDListW(pidl, path)) {
        g_edOut.text = path;
        g_outDir = path;
        g_edOut.caret = (int)g_edOut.text.size();
        g_edOut.anchor = -1;
        saveAppSettings();
    }
    CoTaskMemFree(pidl);
}

static void chooseCookiesFile(void)
{
    wchar_t buf[MAX_PATH * 2] = {0};
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"cookies.txt（Netscape 格式）\0*.txt\0所有文件\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.lpstrTitle = L"选择浏览器扩展导出的 cookies.txt";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;
    if (backendImportCookieFile(buf)) {
        logAppend(L"已选择 cookies.txt: " + std::wstring(buf), LK_OK);
    }
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void focusEdit(int id)
{
    if (g_focusEdit == id) return;
    int old = g_focusEdit;
    if (old == ID_ED_W) editBlur(old, g_edW);
    if (old == ID_ED_H) editBlur(old, g_edH);
    g_focusEdit = id;
    g_focusId = id;
    g_caretOn = TRUE;
    if (!g_timerCaret) g_timerCaret = SetTimer(g_hwnd, 1, 500, NULL);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void blurAllEdits(void)
{
    if (g_focusEdit == ID_ED_W) editBlur(ID_ED_W, g_edW);
    if (g_focusEdit == ID_ED_H) editBlur(ID_ED_H, g_edH);
    if (g_focusEdit == ID_ED_OUT) syncOutDir();
    if (g_focusEdit) {
        g_focusEdit = 0;
        if (g_timerCaret) { KillTimer(g_hwnd, 1); g_timerCaret = 0; }
        InvalidateRect(g_hwnd, NULL, FALSE);
    }
}

static void platformPlaceholder(void)
{
    switch (g_platform) {
    case PLAT_BILI:
        g_edUrl.placeholder = L"粘贴 B站链接，每行一个\n示例：https://www.bilibili.com/video/BV1X54b6zELM";
        break;
    case PLAT_DOUYIN:
        g_edUrl.placeholder = L"粘贴抖音链接，每行一个\n示例：https://www.douyin.com/video/7487123456789";
        break;
    case PLAT_KUAISHOU:
        g_edUrl.placeholder = L"粘贴快手链接，每行一个\n示例：https://www.kuaishou.com/short-video/3xxxxxxxx";
        break;
    case PLAT_XHS:
        g_edUrl.placeholder = L"粘贴小红书笔记链接，每行一个\n示例：https://www.xiaohongshu.com/explore/65abcdef123456";
        break;
    default:
        g_edUrl.placeholder = L"粘贴任意网页网址，扫描页面内所有视频\n示例：https://v.qq.com/x/cover/xxx.html";
        break;
    }
}

static void doCommand(int id, int mx, int my)
{
    switch (id) {
    case ID_MIN:
        ShowWindow(g_hwnd, SW_MINIMIZE);
        return;
    case ID_MAX:
        ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        return;
    case ID_CLOSE:
        /* 走 WM_CLOSE：下载中先弹确认，空闲时直接销毁 */
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        return;
    case ID_SEG0: case ID_SEG0 + 1: case ID_SEG0 + 2: case ID_SEG0 + 3: case ID_SEG0 + 4:
        if (g_platform != id - ID_SEG0) {
            g_platform = id - ID_SEG0;
            platformPlaceholder();
            static const wchar_t *labels[5] = { L"B站", L"抖音", L"快手", L"小红书", L"网页抓取" };
            logAppend(L"切换到 " + std::wstring(labels[g_platform]), LK_DIM);
            saveAppSettings();
            InvalidateRect(g_hwnd, NULL, FALSE);
        }
        return;
    case ID_ED_URL:
        focusEdit(ID_ED_URL);
        editClick(ID_ED_URL, g_edUrl, mx, my, GetKeyState(VK_SHIFT) < 0);
        return;
    case ID_ED_OUT:
        focusEdit(ID_ED_OUT);
        editClick(ID_ED_OUT, g_edOut, mx, my, GetKeyState(VK_SHIFT) < 0);
        return;
    case ID_ED_IMG_W:
        focusEdit(ID_ED_W);
        editClick(ID_ED_W, g_edW, mx, my, GetKeyState(VK_SHIFT) < 0);
        return;
    case ID_ED_IMG_H:
        focusEdit(ID_ED_H);
        editClick(ID_ED_H, g_edH, mx, my, GetKeyState(VK_SHIFT) < 0);
        return;
    case ID_SEL_QUALITY:
        blurAllEdits();
        g_popup.open = TRUE;
        g_popup.id = ID_SEL_QUALITY;
        g_popup.items = popupItems();
        g_popup.sel = g_qualityIdx;
        g_popup.hover = -1;
        hotRect(ID_SEL_QUALITY, &g_popup.anchor);
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_SEL_THREADS:
        blurAllEdits();
        g_popup.open = TRUE;
        g_popup.id = ID_SEL_THREADS;
        g_popup.items = popupItems();
        g_popup.sel = g_threadsIdx;
        g_popup.hover = -1;
        hotRect(ID_SEL_THREADS, &g_popup.anchor);
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_CHK_SUBS:
        g_subs = !g_subs;
        saveAppSettings();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_CHK_IMAGES:
        g_images = !g_images;
        saveAppSettings();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_BTN_PICK:
        blurAllEdits();
        pickFolder();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_BTN_OPEN1:
    case ID_BTN_OPEN2:
        blurAllEdits();
        openFolder(syncOutDir());
        return;
    case ID_BTN_COOKIE:
        blurAllEdits();
        if (g_downloading) {
            /* 下载中重新杀 Chrome/重扫 Cookie 会打断解析并可能并发写 cookies_export.txt */
            logAppend(L"下载进行中，暂不能重新导入 Cookie；请等下载结束后再操作", LK_WARN);
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
        toastConfirmCookie();
        return;
    case ID_BTN_STOP:
        backendStopJob();
        return;
    case ID_BTN_START:
        blurAllEdits();
        syncOutDir();
        logFollowTail();   /* 新任务开始：清掉旧选区并强制跟随最新日志，避免日志停在旧内容上像卡死 */
        backendStartJob();
        return;
    case ID_DLG_OK:
        g_modal.type = 0;
        g_confirmAction = 0;
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_DLG_NO:
        g_modal.type = 0;
        g_confirmAction = 0;
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    case ID_DLG_YES: {
        int act = g_confirmAction;
        g_modal.type = 0;
        g_confirmAction = 0;
        if (act == 1) backendScanCookies(TRUE);
        else if (act == 2) { DestroyWindow(g_hwnd); return; }
        else if (act == 3) chooseCookiesFile();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    default:
        return;
    }
}

// ------------------------------------------------------------------ 弹出菜单命中

static void closePopup(void)
{
    if (!g_popup.open) return;
    g_popup.open = FALSE;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

// ------------------------------------------------------------------ 鼠标

static void onMouseMove(int x, int y)
{
    int id;
    /* 日志拖选进行中：只更新选区终点 */
    if (g_logSelecting) {
        logSelDrag(x, y);
        return;
    }
    /* 输入框拖选进行中：只移动光标，锚点保持在按下位置 */
    if (g_dragEdit) {
        Edit *e = editById(g_dragEdit);
        if (e) {
            editDragTo(g_dragEdit, *e, x, y);
            g_caretOn = TRUE;
            InvalidateRect(g_hwnd, NULL, FALSE);
        }
        return;
    }
    if (g_popup.open) {
        int pid = 0, idx = -1;
        if (popupHit(x, y, &pid, &idx)) {
            if (g_popup.hover != idx) {
                g_popup.hover = idx;
                InvalidateRect(g_hwnd, NULL, FALSE);
            }
        } else if (g_popup.hover != -1) {
            g_popup.hover = -1;
            InvalidateRect(g_hwnd, NULL, FALSE);
        }
        return;
    }
    id = hitTest(x, y);
    if (id != g_hover) {
        int old = g_hover;
        g_hover = id;
        hoverRepaint(g_hwnd, old, id);
    }
    if (!g_tracking) {
        TRACKMOUSEEVENT t;
        t.cbSize = sizeof(t);
        t.dwFlags = TME_LEAVE;
        t.hwndTrack = g_hwnd;
        TrackMouseEvent(&t);
        g_tracking = TRUE;
    }
}

static void onMouseDown(int x, int y)
{
    if (g_modal.type) {
        int id = hitTest(x, y);
        if (id == ID_DLG_OK || id == ID_DLG_YES || id == ID_DLG_NO) {
            uiPressStart(id, x, y);
            g_pressId = id;
        } else if (id == ID_NONE) {
            /* 点遮罩不关闭，避免误触 */
        }
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }

    if (g_popup.open) {
        int id = 0, idx = -1;
        if (popupHit(x, y, &id, &idx)) {
            if (idx >= 0) {
                if (g_popup.id == ID_SEL_QUALITY) g_qualityIdx = idx;
                else if (g_popup.id == ID_SEL_THREADS) g_threadsIdx = idx;
                saveAppSettings();
            }
            g_popup.open = FALSE;
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
        g_popup.open = FALSE;
        InvalidateRect(g_hwnd, NULL, FALSE);
        /* 继续按正常控件处理这次点击 */
    }

    int id = hitTest(x, y);
    if (id == ID_NONE) {
        blurAllEdits();
        if (logHasSel()) logFollowTail();   /* 清选区并恢复自动跟随最新日志 */
        if (g_focusId) { int old = g_focusId; g_focusId = 0; hoverRepaint(g_hwnd, old, 0); }
        return;
    }

    if (id == ID_LOG) {
        blurAllEdits();
        g_focusId = 0;
        logSelStart(x, y);
        SetCapture(g_hwnd);
        SetTimer(g_hwnd, 4, 45, NULL);   /* 拖选到上/下沿按住不动时持续滚动并延伸选区 */
        InvalidateRect(g_hwnd, &L.logView, FALSE);
        return;
    }

    if (id == ID_ED_URL || id == ID_ED_OUT || id == ID_ED_IMG_W || id == ID_ED_IMG_H) {
        doCommand(id, x, y);
        g_dragEdit = id;
        SetCapture(g_hwnd);
        g_caretOn = TRUE;
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    blurAllEdits();
    uiPressStart(id, x, y);
}

static void onMouseUp(int x, int y)
{
    if (g_logSelecting) {
        logSelDrag(x, y);
        logSelEnd();
        KillTimer(g_hwnd, 4);
        if (GetCapture() == g_hwnd) ReleaseCapture();
        return;
    }
    if (g_dragEdit) {
        Edit *e = editById(g_dragEdit);
        if (e) editDragTo(g_dragEdit, *e, x, y);
        g_dragEdit = 0;
        if (GetCapture() == g_hwnd) ReleaseCapture();
        g_caretOn = TRUE;
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    int id = g_pressId;
    uiPressEnd();
    if (!id) return;
    if (g_modal.type) {
        int hit = hitTest(x, y);
        if (hit == id) doCommand(id, x, y);
        return;
    }
    if (hitTest(x, y) == id) doCommand(id, x, y);
}

// ------------------------------------------------------------------ 键盘

static void onKeyDown(WPARAM key, BOOL ctrl, BOOL shift)
{
    if (g_modal.type) {
        /* 弹窗打开时键盘只作用于弹窗：不能穿透触发背后的按钮、也不能把字打进背后的输入框 */
        if (key == VK_ESCAPE) {
            g_modal.type = 0;
            g_confirmAction = 0;
            InvalidateRect(g_hwnd, NULL, FALSE);
        } else if (key == VK_RETURN || key == VK_SPACE) {
            doCommand(g_modal.twoButtons ? ID_DLG_YES : ID_DLG_OK, 0, 0);
        }
        return;
    }
    if (g_focusEdit) {
        Edit *e = NULL;
        if (g_focusEdit == ID_ED_URL) e = &g_edUrl;
        else if (g_focusEdit == ID_ED_OUT) e = &g_edOut;
        else if (g_focusEdit == ID_ED_W) e = &g_edW;
        else if (g_focusEdit == ID_ED_H) e = &g_edH;
        if (e) {
            if (key == VK_ESCAPE) { blurAllEdits(); return; }
            if (key == VK_TAB) {
                int oldFocus = g_focusEdit;
                blurAllEdits();
                g_focusId = oldFocus;
                uiTabFocus();
                return;
            }
            editKey(g_focusEdit, *e, key, ctrl, shift);
            g_caretOn = TRUE;
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
    }
    if (key == VK_TAB) { uiTabFocus(); return; }
    if (ctrl && key == 'C' && logHasSel()) { logSelCopy(); return; }
    if (key == VK_ESCAPE) {
        if (g_popup.open) { closePopup(); return; }
        if (logHasSel()) { logFollowTail(); return; }
    }
    if ((key == VK_RETURN || key == VK_SPACE) && g_focusId) {
        doCommand(g_focusId, 0, 0);
        return;
    }
}

// ------------------------------------------------------------------ 窗口绘制与消息

static LRESULT hitTestNc(HWND hwnd, int sx, int sy)
{
    POINT pt = { sx, sy };
    ScreenToClient(hwnd, &pt);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int edge = PX(7);

    if (!IsZoomed(hwnd)) {
        if (pt.y < edge && pt.x < edge) return HTTOPLEFT;
        if (pt.y < edge && pt.x >= rc.right - edge) return HTTOPRIGHT;
        if (pt.y >= rc.bottom - edge && pt.x < edge) return HTBOTTOMLEFT;
        if (pt.y >= rc.bottom - edge && pt.x >= rc.right - edge) return HTBOTTOMRIGHT;
        if (pt.y < edge) return HTTOP;
        if (pt.y >= rc.bottom - edge) return HTBOTTOM;
        if (pt.x < edge) return HTLEFT;
        if (pt.x >= rc.right - edge) return HTRIGHT;
    }
    (void)hwnd;
    return 0;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCCALCSIZE:
        /* wp=TRUE / FALSE 都必须返回 0：一旦落到 DefWindowProc，它会按 WS_THICKFRAME
           算出 7px 左右的非客户帧，DWM 把这圈画成经典浅色边框，就是那圈白框。
           最大化也不内缩：矩形已由 WM_GETMINMAXINFO 限制在工作区，内缩反而留一圈白边 */
        return 0;
    case WM_NCACTIVATE:
        /* 默认处理会用系统画刷重画一圈非客户边框（就是边缘那圈白框），这里直接吃掉并重绘客户区 */
        InvalidateRect(hwnd, NULL, FALSE);
        return TRUE;
    case WM_NCPAINT:
        return 0;
    case WM_NCHITTEST: {
        LRESULT ht = hitTestNc(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (ht) return ht;
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        if (pt.y < L.ch) {
            int id = hitTest(pt.x, pt.y);
            if (id == ID_MIN || id == ID_MAX || id == ID_CLOSE) return HTCLIENT;
            if (pt.y >= 0) return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO *)lp;
        m->ptMinTrackSize.x = PX(860);
        m->ptMinTrackSize.y = PX(680);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            /* ptMaxPosition 是相对显示器左上角的偏移，不能直接给绝对工作区坐标，
               否则副屏（非 0,0 原点）上最大化会偏出屏幕 */
            m->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
            m->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
            m->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
            m->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
        }
        return 0;
    }
    case WM_NCLBUTTONDBLCLK:
        if (wp == HTCAPTION) {
            ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        break;
    case WM_PAINT:
        paintAll(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wp == 1) {
            g_caretOn = !g_caretOn;
            if (g_focusEdit) {
                RECT r;
                if (hotRect(g_focusEdit, &r)) InvalidateRect(hwnd, &r, FALSE);
                else InvalidateRect(hwnd, NULL, FALSE);
            }
        } else if (wp == 2) {
            BOOL need = FALSE;
            if (g_rippleT < 1000) { g_rippleT += 55; need = TRUE; if (g_rippleT > 1000) g_rippleT = 1000; }
            if (g_dialogAnim) {
                g_dlgT += 70;
                if (g_dlgT >= 1000) { g_dlgT = 1000; g_dialogAnim = FALSE; }
                need = TRUE;
            }
            if (need) InvalidateRect(hwnd, NULL, FALSE);
            else { KillTimer(hwnd, 2); g_timerAnim = 0; }
        } else if (wp == 3) {
            if (g_fadeAlpha < 255) {
                g_fadeAlpha += 18;
                if (g_fadeAlpha > 255) g_fadeAlpha = 255;
                SetLayeredWindowAttributes(hwnd, 0, (BYTE)g_fadeAlpha, LWA_ALPHA);
            } else {
                KillTimer(hwnd, 3);
                g_timerFade = 0;
            }
        } else if (wp == 4) {
            /* 日志拖选：鼠标按住停在上/下沿时持续滚动 */
            if (g_logSelecting) logSelTick();
            else KillTimer(hwnd, 4);
        }
        return 0;
    case WM_MOUSEMOVE:
        onMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSELEAVE:
        g_tracking = FALSE;
        if (g_hover) {
            int old = g_hover;
            g_hover = 0;
            hoverRepaint(hwnd, old, 0);
        }
        return 0;
    case WM_LBUTTONDOWN:
        onMouseDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        onMouseUp(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_LBUTTONDBLCLK: {
        /* 窗口带 CS_DBLCLKS：双击产生的第二下是 DBLCLK 而不是 LBUTTONDOWN，必须接住 */
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int id = g_modal.type ? ID_NONE : hitTest(x, y);
        if (id == ID_ED_URL || id == ID_ED_OUT || id == ID_ED_IMG_W || id == ID_ED_IMG_H) {
            Edit *e = editById(id);
            if (e) {
                if (g_focusEdit != id) doCommand(id, x, y);
                else editSelectWord(id, *e, x, y);
                g_dragEdit = 0;
                g_caretOn = TRUE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        onMouseDown(x, y);
        return 0;
    }
    case WM_RBUTTONUP: {
        /* 日志区已有选区时，右键直接复制 */
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (logHasSel() && PtInRect(&L.logView, pt)) {
            logSelCopy();
            InvalidateRect(hwnd, &L.logView, FALSE);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if ((HWND)lp != hwnd) {
            if (g_dragEdit) g_dragEdit = 0;
            if (g_logSelecting) { logSelEnd(); KillTimer(hwnd, 4); }
        }
        return 0;
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        if (g_modal.type) {
            int step = (delta > 0 ? -2 : 2);
            int n = (int)g_modal.lines.size();
            int viewH = modalRect().bottom - modalRect().top - PX(150);
            int vis = viewH / PX(20);
            int maxScroll = n - vis;
            if (maxScroll < 0) maxScroll = 0;
            g_modal.scroll += step;
            if (g_modal.scroll < 0) g_modal.scroll = 0;
            if (g_modal.scroll > maxScroll) g_modal.scroll = maxScroll;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        RECT ur;
        if (hotRect(ID_ED_URL, &ur) && PtInRect(&ur, pt) && g_edUrl.multiline) {
            /* 多行链接输入框：滚轮翻行 */
            editWheel(ID_ED_URL, g_edUrl, delta);
            InvalidateRect(hwnd, &ur, FALSE);
            return 0;
        }
        RECT lv;
        if (hotRect(ID_LOG, &lv) && PtInRect(&lv, pt)) {
            /* 滚轮向上 = 看更早的日志（g_logScroll 是从底部往上数了几行，越大越靠前） */
            int lines = delta > 0 ? 3 : -3;
            int viewH = (int)(lv.bottom - lv.top) - PX(20);
            int visRows = viewH / PX(18);
            if (visRows < 1) visRows = 1;
            int maxScroll = g_logRows - visRows;
            if (maxScroll < 0) maxScroll = 0;
            g_logScroll += lines;
            if (g_logScroll < 0) g_logScroll = 0;
            if (g_logScroll > maxScroll) g_logScroll = maxScroll;
            if (g_logSelecting) {
                /* 拖选时空格滚轮翻日志：选区终点跟着鼠标所在的新行走 */
                g_logAutoScroll = FALSE;
                logSelSync();
            } else {
                g_logAutoScroll = (g_logScroll == 0);
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        return 0;
    }
    case WM_KEYDOWN:
        onKeyDown(wp, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0);
        return 0;
    case WM_CHAR: {
        if (g_modal.type) return 0;   /* 弹窗打开时字符不落进背后的输入框 */
        wchar_t ch = (wchar_t)wp;
        if (g_focusEdit && ch >= 32 && ch != 127) {
            Edit *e = NULL;
            if (g_focusEdit == ID_ED_URL) e = &g_edUrl;
            else if (g_focusEdit == ID_ED_OUT) e = &g_edOut;
            else if (g_focusEdit == ID_ED_W) e = &g_edW;
            else if (g_focusEdit == ID_ED_H) e = &g_edH;
            if (e) {
                if (g_focusEdit == ID_ED_URL && ch == L'\r') ch = L'\n';
                editChar(g_focusEdit, *e, ch);
                g_caretOn = TRUE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    }
    case WM_PASTE:
        if (g_focusEdit) {
            Edit *e = NULL;
            if (g_focusEdit == ID_ED_URL) e = &g_edUrl;
            else if (g_focusEdit == ID_ED_OUT) e = &g_edOut;
            else if (g_focusEdit == ID_ED_W) e = &g_edW;
            else if (g_focusEdit == ID_ED_H) e = &g_edH;
            if (e) {
                editPaste(g_focusEdit, *e);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        break;
    case WM_SETCURSOR: {
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            int id = hitTest(pt.x, pt.y);
            if (id == ID_ED_URL || id == ID_ED_OUT || id == ID_ED_IMG_W || id == ID_ED_IMG_H || id == ID_LOG) {
                SetCursor(LoadCursorW(NULL, IDC_IBEAM));
                return TRUE;
            }
            if (id != ID_NONE) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
        }
        break;
    }
    case WM_APP_EVENT:
        backendDrain();
        return 0;
    case WM_SIZE:
        g_bgDirty = TRUE;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        g_dpi = LOWORD(wp);
        g_f = g_dpi / 96.0f;
        g_scale = (int)(g_f * 100);
        computeTheme();
        rebuildFonts();
        L.ch = PX(44);
        L.gap = PX(10);
        L.padX = PX(16);
        g_bgDirty = TRUE;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE:
        if (g_downloading) { blurAllEdits(); toastConfirmExit(); return 0; }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        saveAppSettings();
        backendShutdown();
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        KillTimer(hwnd, 3);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    g_dc = CreateCompatibleDC(NULL);
    if (!g_dc) return 1;

    unsigned int dpi = 96;
    {
        typedef UINT (WINAPI *PFN_GETDPI)(void);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        PFN_GETDPI p = u32 ? (PFN_GETDPI)(void *)GetProcAddress(u32, "GetDpiForSystem") : NULL;
        if (p) dpi = p();
    }
    g_dpi = dpi;
    g_f = dpi / 96.0f;
    g_scale = (int)(g_f * 100);
    computeTheme();
    rebuildFonts();
    L.ch = PX(44);
    L.gap = PX(10);
    L.padX = PX(16);
    loadAppSettings();
    platformPlaceholder();

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"LightningDownloadNative";
    if (!RegisterClassExW(&wc)) return 1;

    int w = PX(960), h = PX(760);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (sw - w) / 2, y = (sh - h) / 2;

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"闪电下载 · 视频下载器",
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                WS_CLIPCHILDREN, x, y, w, h, NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;

    if (!wc.hIcon) {
        std::wstring ico = pathJoin(appDir(), L"src\\renderer\\assets\\icon.ico");
        HICON ic = (HICON)LoadImageW(NULL, ico.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
        if (ic) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)ic);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)ic);
        }
    }

    applyRoundedCorners(hwnd);
    backendInit(hwnd);
    cleanupStaleParts(g_outDir);   /* 清理上次异常退出遗留的 .part_* 分块临时目录 */

    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    g_timerFade = SetTimer(hwnd, 3, 20, NULL);

    logAppend(L"闪电下载 · 原生 C++ 版（玻璃拟态界面）", LK_LINE);
    logAppend(L"界面框架取自 E:\\C++ 预制样式，下载内核沿用 yt-dlp / Playwright 后端", LK_DIM);
    backendDetect();
    SetTimer(hwnd, 2, 16, NULL);
    g_timerAnim = 1;

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
