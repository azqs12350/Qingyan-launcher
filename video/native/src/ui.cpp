// 界面层：布局、自绘控件、编辑框、下拉、弹窗、绘制
#include "app.h"
#include <algorithm>
#include <cmath>
#include <map>

Layout L;
int g_hover = 0, g_active = 0, g_pressId = 0, g_focusId = 0;
int g_rippleId = 0, g_rippleX = 0, g_rippleY = 0, g_rippleMaxR = 0, g_rippleT = 1000;
BOOL g_dialogAnim = FALSE;
int  g_dlgT = 1000;
int  g_focusEdit = 0;
BOOL g_caretOn = TRUE;

Edit g_edUrl, g_edOut, g_edW, g_edH;
Popup g_popup;
Modal g_modal;
std::vector<LogLine> g_log;
int g_logScroll = 0;
int g_logRows = 0;
BOOL g_logAutoScroll = TRUE;

// ------------------------------------------------------------------ 日志选区
// 全部日志拼成一整段文本（条目间以 \n 分隔），选区用扁平文本下标表示；
// 折行只影响屏幕行号，不影响选区本身，所以拖选期间仍有新日志追加也不会错位
std::wstring g_logFlat;
struct LogRowSpan { int start, end; };
static std::vector<LogRowSpan> g_logSpan;
int  g_logSelAnchor = -1;
int  g_logSelCaret = -1;
BOOL g_logSelecting = FALSE;

static BOOL setClipboardText(const std::wstring &text)
{
    if (text.empty()) return FALSE;
    if (!OpenClipboard(g_hwnd)) return FALSE;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    BOOL ok = FALSE;
    if (h) {
        wchar_t *p = (wchar_t *)GlobalLock(h);
        if (p) {
            memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            ok = SetClipboardData(CF_UNICODETEXT, h) != NULL;
        }
        if (!ok) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}

// 日志等宽字体单字符宽度缓存（调用前 g_dc 必须已选中 fMonoSm）
static std::map<wchar_t, int> g_logCharW;
static int g_logCharWScale = -1;
static int logCharW(wchar_t ch)
{
    if (g_logCharWScale != g_scale) { g_logCharW.clear(); g_logCharWScale = g_scale; }
    auto it = g_logCharW.find(ch);
    if (it != g_logCharW.end()) return it->second;
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32W(g_dc, &ch, 1, &sz);
    g_logCharW[ch] = sz.cx;
    return sz.cx;
}

BOOL logHasSel(void)
{
    return g_logSelAnchor >= 0 && g_logSelCaret >= 0 && g_logSelAnchor != g_logSelCaret;
}

void logSelClear(void)
{
    g_logSelAnchor = -1;
    g_logSelCaret = -1;
    g_logSelecting = FALSE;
}

/* 恢复日志自动跟随（回到最新一行）。此前清掉选区/取消暂停后没有恢复自动跟随，
   日志会一直停在被选中的旧内容上，新日志全在视野外，看起来像「卡死」 */
void logFollowTail(void)
{
    g_logSelAnchor = -1;
    g_logSelCaret = -1;
    g_logSelecting = FALSE;
    g_logAutoScroll = TRUE;
    g_logScroll = 0;
    InvalidateRect(g_hwnd, &L.logView, FALSE);
}

/* 一条日志按日志区宽度折成几行（与日志绘制里的折行算法一致）。
   暂停自动跟随时每追加一条就要多滚这么多行，视图才会真正停在原处 */
int logWrapRows(const std::wstring &s)
{
    if (s.empty()) return 1;
    RECT v = L.logView;
    int pad = PX(10);
    int maxW = v.right - PX(8) - (v.left + pad);
    if (maxW <= 0) return 1;
    HGDIOBJ oldF = SelectObject(g_dc, fMonoSm);
    int rows = 1, w = 0;
    for (wchar_t c : s) {
        int cw = logCharW(c);
        if (w + cw > maxW && w > 0) { rows++; w = 0; }
        w += cw;
    }
    SelectObject(g_dc, oldF);
    return rows;
}

static int logPosAt(int x, int y)
{
    if (g_logSpan.empty()) return 0;
    RECT v = L.logView;
    int pad = PX(10);
    int lineH = PX(18);
    int rows = (v.bottom - v.top - pad * 2) / lineH;
    if (rows < 1) rows = 1;
    int totalRows = (int)g_logSpan.size();
    int bottom = totalRows - g_logScroll;
    if (bottom > totalRows) bottom = totalRows;
    if (bottom < 0) bottom = 0;
    int first = bottom - rows;
    if (first < 0) first = 0;

    int row = first + (y - (v.top + pad)) / lineH;
    if (row < 0) row = 0;
    if (row >= totalRows) row = totalRows - 1;
    const LogRowSpan &sp = g_logSpan[row];
    if (sp.end <= sp.start) return sp.start;

    HGDIOBJ oldF = SelectObject(g_dc, fMonoSm);
    int localX = x - (v.left + pad);
    int pos = sp.start, w = 0;
    for (int i = sp.start; i < sp.end && i < (int)g_logFlat.size(); i++) {
        int cw = logCharW(g_logFlat[i]);
        if (localX < w + cw / 2) break;
        w += cw;
        pos = i + 1;
    }
    SelectObject(g_dc, oldF);
    return pos;
}

void logSelStart(int x, int y)
{
    int pos = logPosAt(x, y);
    g_logSelAnchor = pos;
    g_logSelCaret = pos;
    g_logSelecting = TRUE;
    /* 不在这里关自动跟随：只是单击定位时仍要跟随最新日志；
       真正拖出选区后由 logSelDrag 关闭 */
}

static int g_logDragX = 0, g_logDragY = 0;   // 拖选时鼠标最后位置（边缘自动滚动、滚轮滚动后重算选区终点用）

/* 拖选时滚一格（方向由鼠标相对日志区的位置决定），返回是否真的滚动了 */
static BOOL logSelScrollByMouse(void)
{
    RECT v = L.logView;
    int pad = PX(10);
    int lineH = PX(18);
    int rows = (v.bottom - v.top - pad * 2) / lineH;
    if (rows < 1) rows = 1;
    int maxScroll = (int)g_logSpan.size() - rows;
    if (maxScroll < 0) maxScroll = 0;
    /* 拖出可视区下沿 → 往新日志方向滚；拖出上沿 → 往旧日志方向滚 */
    if (g_logDragY >= v.bottom - pad && g_logScroll > 0) {
        g_logScroll--;
        return TRUE;
    }
    if (g_logDragY < v.top + pad && g_logScroll < maxScroll) {
        g_logScroll++;
        return TRUE;
    }
    return FALSE;
}

void logSelDrag(int x, int y)
{
    if (!g_logSelecting || g_logSpan.empty()) return;
    g_logDragX = x;
    g_logDragY = y;
    if (logSelScrollByMouse()) g_logAutoScroll = FALSE;
    g_logSelCaret = logPosAt(x, y);
    if (logHasSel()) g_logAutoScroll = FALSE;   /* 真的拖出了选区才暂停跟随，便于复制 */
    InvalidateRect(g_hwnd, &L.logView, FALSE);
}

/* 鼠标停在日志区上/下沿不动时键盘不再有 WM_MOUSEMOVE，由定时器驱动持续滚动并延伸选区 */
void logSelTick(void)
{
    if (!g_logSelecting || g_logSpan.empty()) return;
    if (logSelScrollByMouse()) {
        g_logAutoScroll = FALSE;
        g_logSelCaret = logPosAt(g_logDragX, g_logDragY);
        InvalidateRect(g_hwnd, &L.logView, FALSE);
    }
}

/* 拖选过程中用鼠标滚轮滚动：视图滚了，选区终点也要按鼠标所在的新行重算 */
void logSelSync(void)
{
    if (!g_logSelecting || g_logSpan.empty()) return;
    g_logSelCaret = logPosAt(g_logDragX, g_logDragY);
    InvalidateRect(g_hwnd, &L.logView, FALSE);
}

void logSelEnd(void)
{
    g_logSelecting = FALSE;
    if (!logHasSel()) {
        g_logSelAnchor = -1;
        g_logSelCaret = -1;
        /* 只是单击没拖出选区：恢复自动跟随；否则用户滑一下就再也看不到新日志了 */
        if (g_logScroll == 0) g_logAutoScroll = TRUE;
    }
    InvalidateRect(g_hwnd, &L.logView, FALSE);
}

BOOL logSelCopy(void)
{
    if (!logHasSel() || g_logFlat.empty()) return FALSE;
    int a = std::min(g_logSelAnchor, g_logSelCaret);
    int b = std::max(g_logSelAnchor, g_logSelCaret);
    if (a < 0) a = 0;
    if (b > (int)g_logFlat.size()) b = (int)g_logFlat.size();
    if (b <= a) return FALSE;
    std::wstring out;
    for (int i = a; i < b; i++) {
        wchar_t c = g_logFlat[i];
        if (c == L'\n') { out += L"\r\n"; }
        else if (c != L'\r') out.push_back(c);
    }
    return setClipboardText(out);
}

// ------------------------------------------------------------------ 热区
#define MAXHOT 260
struct Hot { RECT r; int id; };
static Hot g_hot[MAXHOT];
static int g_hotN = 0;

void hotAdd(int id, RECT r)
{
    if (id == ID_NONE) return;
    if (g_hotN < MAXHOT) { g_hot[g_hotN].id = id; g_hot[g_hotN].r = r; g_hotN++; }
}

void uiResetHots(void) { g_hotN = 0; }

int hitTest(int x, int y)
{
    int i;
    if (g_modal.type) {
        for (i = 0; i < g_hotN; i++)
            if ((g_hot[i].id == ID_DLG_OK || g_hot[i].id == ID_DLG_YES || g_hot[i].id == ID_DLG_NO) &&
                x >= g_hot[i].r.left && x < g_hot[i].r.right &&
                y >= g_hot[i].r.top && y < g_hot[i].r.bottom)
                return g_hot[i].id;
        return ID_NONE;
    }
    for (i = 0; i < g_hotN; i++)
        if (x >= g_hot[i].r.left && x < g_hot[i].r.right &&
            y >= g_hot[i].r.top && y < g_hot[i].r.bottom)
            return g_hot[i].id;
    return ID_NONE;
}

BOOL hotRect(int id, RECT *out)
{
    int i;
    for (i = 0; i < g_hotN; i++)
        if (g_hot[i].id == id) { *out = g_hot[i].r; return TRUE; }
    return FALSE;
}

static RECT expandR(RECT r, int d)
{ r.left -= d; r.top -= d; r.right += d; r.bottom += d; return r; }

void hoverRepaint(HWND hwnd, int oldId, int newId)
{
    RECT a, b;
    BOOL ha = oldId ? hotRect(oldId, &a) : FALSE;
    BOOL hb = newId ? hotRect(newId, &b) : FALSE;
    if (ha && hb) {
        RECT u;
        u.left   = std::min(a.left, b.left);
        u.top    = std::min(a.top, b.top);
        u.right  = std::max(a.right, b.right);
        u.bottom = std::max(a.bottom, b.bottom);
        u = expandR(u, PX(34));
        InvalidateRect(hwnd, &u, FALSE);
    } else if (ha) {
        a = expandR(a, PX(34));
        InvalidateRect(hwnd, &a, FALSE);
    } else if (hb) {
        b = expandR(b, PX(34));
        InvalidateRect(hwnd, &b, FALSE);
    } else {
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

// ------------------------------------------------------------------ 编辑框

struct VLine { int start, end, y; };

static int editLineH(Edit &e)
{
    return PX(e.kind == ED_URLS ? 19 : 20);
}

static void measureRun(const wchar_t *s, int n, int *w)
{
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(g_dc, s, n, &sz);
    *w = sz.cx;
}

// 折行布局：返回可视行；wrapW<=0 表示不折行（单行）
static void doLayout(Edit &e, int wrapW, std::vector<VLine> &lines, int lineH)
{
    lines.clear();
    int len = (int)e.text.size();
    int i = 0, y = 0;
    if (!e.multiline) {
        VLine v = { 0, len, 0 };
        lines.push_back(v);
        return;
    }
    while (i <= len) {
        int start = i;
        int x = 0;
        while (i < len) {
            wchar_t c = e.text[i];
            if (c == L'\n') { i++; break; }
            int cw = 0;
            measureRun(&e.text[i], 1, &cw);
            if (wrapW > 0 && x + cw > wrapW && i > start) break;
            x += cw;
            i++;
        }
        VLine v = { start, i, y };
        if (i <= len && i > start && e.text[i - 1] == L'\n') v.end = i - 1;
        lines.push_back(v);
        y += lineH;
        if (i >= len) break;
        if (lines.size() > 4096) break;
    }
    if (lines.empty()) { VLine v = { 0, 0, 0 }; lines.push_back(v); }
}

static int lineOfCaret(Edit &e, const std::vector<VLine> &lines, int caret, int *xOut)
{
    int idx = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        const VLine &v = lines[i];
        if (caret >= v.start && caret <= v.end) {
            int w = 0;
            if (caret > v.start) measureRun(&e.text[v.start], caret - v.start, &w);
            *xOut = w;
            return (int)i;
        }
        idx = (int)i;
    }
    *xOut = 0;
    return idx;
}

static void ensureVisible(Edit &e, const std::vector<VLine> &lines, int caretLine, int caretX, int viewW, int viewH, int lineH)
{
    if (!e.multiline) {
        if (caretX - e.scroll + PX(12) > viewW) e.scroll = caretX - viewW + PX(16);
        if (caretX - e.scroll < PX(6)) e.scroll = caretX - PX(6);
        if (e.scroll < 0) e.scroll = 0;
        return;
    }
    int maxFirst = (int)lines.size() - 1;
    int visible = viewH / lineH;
    if (visible < 1) visible = 1;
    if (caretLine < e.scroll) e.scroll = caretLine;
    if (caretLine >= e.scroll + visible) e.scroll = caretLine - visible + 1;
    if (e.scroll < 0) e.scroll = 0;
    if (e.scroll > maxFirst) e.scroll = maxFirst;
}

int editDraw(int id, Edit &e, RECT box, HFONT f, BOOL focused)
{
    int lineH = editLineH(e);
    RECT inner = box;
    inner.left += PX(10);
    inner.right -= PX(10);
    if (e.multiline) {
        inner.top += PX(7);
        inner.bottom -= PX(6);
    } else {
        /* 单行：按行高垂直居中，避免小高度输入框把文字底部裁掉 */
        int pad = (box.bottom - box.top - lineH) / 2;
        if (pad < PX(2)) pad = PX(2);
        inner.top += pad;
        inner.bottom -= pad;
    }

    rrFill(box, PX(9), focused ? ARGB(84, 0, 0, 0) : g_th.field,
                       focused ? ARGB(84, 0, 0, 0) : g_th.field);
    rrStroke(box, PX(9), 1, focused ? ARGB(140, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent))
                                   : g_th.fieldEdge);

    HGDIOBJ oldFont = SelectObject(g_dc, f);
    int viewW = inner.right - inner.left;
    int viewH = inner.bottom - inner.top;
    std::vector<VLine> lines;
    doLayout(e, e.multiline ? viewW : 0, lines, lineH);

    int caretLine = 0, caretX = 0;
    if (focused) {
        caretLine = lineOfCaret(e, lines, e.caret, &caretX);
        ensureVisible(e, lines, caretLine, caretX, viewW, viewH, lineH);
    }

    HRGN rg = CreateRectRgn(inner.left, inner.top, inner.right, inner.bottom);
    SelectClipRgn(g_dc, rg);
    SetBkMode(g_dc, TRANSPARENT);

    if (e.text.empty() && !e.placeholder.empty()) {
        SetTextColor(g_dc, RGB(118, 122, 134));
        int y = inner.top;
        size_t p = 0;
        while (p <= e.placeholder.size()) {
            size_t q = e.placeholder.find(L'\n', p);
            if (q == std::wstring::npos) q = e.placeholder.size();
            std::wstring ln = e.placeholder.substr(p, q - p);
            if (!ln.empty()) TextOutW(g_dc, inner.left, y, ln.c_str(), (int)ln.size());
            y += lineH;
            if (q >= e.placeholder.size()) break;
            if (y > inner.bottom - lineH / 2) break;
            p = q + 1;
        }
    } else {
        int first = e.multiline ? e.scroll : 0;
        int xoff = e.multiline ? 0 : (focused ? e.scroll : 0);
        int selFrom = -1, selTo = -1;
        if (focused && e.anchor >= 0 && e.anchor != e.caret) {
            selFrom = std::min(e.anchor, e.caret);
            selTo = std::max(e.anchor, e.caret);
        }
        for (size_t li = first; li < lines.size(); li++) {
            const VLine &v = lines[li];
            int y = inner.top + v.y - (e.multiline ? lines[first].y : 0);
            if (y > inner.bottom) break;
            if (y + lineH < inner.top) continue;
            if (selFrom >= 0 && selTo > v.start && selFrom < v.end) {
                int a = std::max(selFrom, v.start), b = std::min(selTo, v.end);
                int x0 = 0, x1 = 0, w0 = 0, w1 = 0;
                measureRun(&e.text[v.start], a - v.start, &w0);
                measureRun(&e.text[v.start], b - v.start, &w1);
                x0 = inner.left + w0 - xoff;
                x1 = inner.left + w1 - xoff;
                rectFill(x0, y, x1 - x0, lineH, ARGB(70, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
            }
            if (v.end > v.start) {
                std::wstring sub = e.text.substr(v.start, v.end - v.start);
                SetTextColor(g_dc, RGB(R_OF(g_th.fieldText), G_OF(g_th.fieldText), B_OF(g_th.fieldText)));
                TextOutW(g_dc, inner.left - xoff, y, sub.c_str(), (int)sub.size());
            }
        }

        if (focused && g_caretOn) {
            int cy = inner.top + lines[caretLine].y - (e.multiline ? lines[first].y : 0);
            int cx = inner.left + caretX - (e.multiline ? 0 : e.scroll);
            rectFill(cx, cy + PX(1), PX(1) + 1, lineH - PX(2),
                     ARGB(230, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        }
    }

    SelectClipRgn(g_dc, NULL);
    DeleteObject(rg);
    SelectObject(g_dc, oldFont);

    /* 多行时右侧的细滚动提示 */
    if (e.multiline && (int)lines.size() * lineH > viewH) {
        int trackH = viewH;
        int thumbH = std::max(PX(24), (int)((float)trackH * viewH / (float)((int)lines.size() * lineH)));
        int travel = trackH - thumbH;
        int maxScroll = (int)lines.size() - std::max(1, viewH / lineH);
        int pos = (maxScroll > 0) ? (int)((float)travel * e.scroll / maxScroll) : 0;
        RECT tb = { box.right - PX(5), inner.top, box.right - PX(3), inner.top + trackH };
        RECT th = { tb.left, inner.top + pos, tb.right, inner.top + pos + thumbH };
        rrFill(tb, PX(1), ARGB(26, 255, 255, 255), ARGB(26, 255, 255, 255));
        rrFill(th, PX(1), ARGB(110, 255, 255, 255), ARGB(110, 255, 255, 255));
    }

    hotAdd(id, box);
    return 0;
}

/* ---------- 编辑框快捷键辅助 ---------- */

static bool editIsWordChar(wchar_t c)
{
    return !(c == L' ' || c == L'\t' || c == L'\r' || c == L'\n');
}

static int editWordLeft(const std::wstring &t, int p)
{
    while (p > 0 && !editIsWordChar(t[p - 1])) p--;
    while (p > 0 && editIsWordChar(t[p - 1])) p--;
    return p;
}

static int editWordRight(const std::wstring &t, int p)
{
    int n = (int)t.size();
    while (p < n && editIsWordChar(t[p])) p++;
    while (p < n && !editIsWordChar(t[p])) p++;
    return p;
}

/* 光标所在可视行的首/尾（Home / End 用；单行即整段文本首尾） */
static void editLineRange(int id, Edit &e, int *lstart, int *lend)
{
    int ls = 0, le = (int)e.text.size();
    RECT box;
    if (e.multiline && hotRect(id, &box)) {
        RECT inner = box;
        inner.left += PX(10);
        inner.right -= PX(10);
        std::vector<VLine> lines;
        doLayout(e, inner.right - inner.left, lines, editLineH(e));
        int cx = 0;
        int li = lineOfCaret(e, lines, e.caret, &cx);
        ls = lines[li].start;
        le = lines[li].end;
    }
    *lstart = ls;
    *lend = le;
}

/* 光标上下移动若干可视行（↑↓ / PageUp / PageDown 共用），保持横向大致位置 */
static void editMoveLines(int id, Edit &e, int delta)
{
    RECT vr;
    if (!hotRect(id, &vr)) return;
    int wrapW = vr.right - vr.left - PX(20);
    std::vector<VLine> lines;
    doLayout(e, wrapW, lines, editLineH(e));
    int cx = 0, li = lineOfCaret(e, lines, e.caret, &cx);
    int nl = li + delta;
    if (nl < 0) nl = 0;
    if (nl >= (int)lines.size()) nl = (int)lines.size() - 1;
    const VLine &v = lines[nl];
    int best = v.start, bestd = 1 << 30;
    for (int i = v.start; i <= v.end; i++) {
        int w = 0;
        if (i > v.start) measureRun(&e.text[v.start], i - v.start, &w);
        int d = abs(w - cx);
        if (d < bestd) { bestd = d; best = i; }
    }
    e.caret = best;
}

static void editPushUndo(Edit &e)
{
    EditSnap s;
    s.text = e.text;
    s.caret = e.caret;
    s.anchor = e.anchor;
    e.undo.push_back(s);
    if (e.undo.size() > 200) e.undo.erase(e.undo.begin(), e.undo.begin() + 100);
    e.redo.clear();
}

static void editRestoreSnap(Edit &e, const EditSnap &s)
{
    e.text = s.text;
    e.caret = s.caret;
    e.anchor = s.anchor;
    if (e.caret < 0) e.caret = 0;
    if (e.caret > (int)e.text.size()) e.caret = (int)e.text.size();
}

static BOOL editUndo(Edit &e)
{
    if (e.undo.empty()) return FALSE;
    EditSnap cur;
    cur.text = e.text; cur.caret = e.caret; cur.anchor = e.anchor;
    e.redo.push_back(cur);
    editRestoreSnap(e, e.undo.back());
    e.undo.pop_back();
    return TRUE;
}

static BOOL editRedo(Edit &e)
{
    if (e.redo.empty()) return FALSE;
    EditSnap cur;
    cur.text = e.text; cur.caret = e.caret; cur.anchor = e.anchor;
    e.undo.push_back(cur);
    editRestoreSnap(e, e.redo.back());
    e.redo.pop_back();
    return TRUE;
}

static void editCopySel(Edit &e)
{
    if (!(e.anchor >= 0 && e.anchor != e.caret)) return;
    int a = std::min(e.anchor, e.caret), b = std::max(e.anchor, e.caret);
    std::wstring sel = e.text.substr(a, b - a);
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (sel.size() + 1) * sizeof(wchar_t));
    if (h) {
        wchar_t *p = (wchar_t *)GlobalLock(h);
        memcpy(p, sel.c_str(), (sel.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        SetClipboardData(CF_UNICODETEXT, h);
    }
    CloseClipboard();
}

void editKey(int id, Edit &e, WPARAM key, BOOL ctrl, BOOL shift)
{
    int len = (int)e.text.size();
    if (e.caret < 0) e.caret = 0;
    if (e.caret > len) e.caret = len;
    BOOL hasSel = (e.anchor >= 0 && e.anchor != e.caret);
    int from = hasSel ? std::min(e.anchor, e.caret) : e.caret;
    int to = hasSel ? std::max(e.anchor, e.caret) : e.caret;
    int origCaret = e.caret;

    auto moveTo = [&](int pos) {
        if (pos < 0) pos = 0;
        if (pos > len) pos = len;
        if (shift) { if (e.anchor < 0) e.anchor = origCaret; }
        else e.anchor = -1;
        e.caret = pos;
    };
    auto moveLines = [&](int delta) {
        if (!e.multiline) return;
        if (shift) { if (e.anchor < 0) e.anchor = origCaret; }
        else e.anchor = -1;
        editMoveLines(id, e, delta);
    };
    auto deleteRange = [&](int a, int b) {
        if (b <= a) return;
        editPushUndo(e);
        e.text.erase(a, b - a);
        e.caret = a;
        e.anchor = -1;
    };
    auto cutSel = [&]() {
        if (!hasSel) return;
        editCopySel(e);
        deleteRange(from, to);
    };
    auto delWordBack = [&]() {
        if (hasSel) { deleteRange(from, to); return; }
        if (e.caret <= 0) return;
        int p = editWordLeft(e.text, e.caret);
        if (p >= e.caret) p = e.caret - 1;
        deleteRange(p, e.caret);
    };
    auto delWordFwd = [&]() {
        if (hasSel) { deleteRange(from, to); return; }
        if (e.caret >= len) return;
        int p = editWordRight(e.text, e.caret);
        if (p <= e.caret) p = e.caret + 1;
        deleteRange(e.caret, p);
    };

    if (key == VK_INSERT) {               /* Shift+Insert 粘贴 / Ctrl+Insert 复制 */
        if (shift) editPaste(id, e);
        else if (ctrl) editCopySel(e);
        return;
    }

    if (ctrl) {
        switch (key) {
        case 'A': e.anchor = 0; e.caret = len; return;          /* 全选 */
        case 'C': editCopySel(e); return;                       /* 复制 */
        case 'V': editPaste(id, e); return;                     /* 粘贴 */
        case 'X': cutSel(); return;                             /* 剪切 */
        case 'Z': if (shift) editRedo(e); else editUndo(e); return;   /* 撤销 / Ctrl+Shift+Z 重做 */
        case 'Y': editRedo(e); return;                          /* 重做 */
        case VK_LEFT:  moveTo(hasSel && !shift ? from : editWordLeft(e.text, e.caret)); return;    /* 按词左移 */
        case VK_RIGHT: moveTo(hasSel && !shift ? to : editWordRight(e.text, e.caret)); return;     /* 按词右移 */
        case VK_HOME:  moveTo(0); return;                       /* 到全文开头 */
        case VK_END:   moveTo(len); return;                     /* 到全文结尾 */
        case VK_BACK:  delWordBack(); return;                   /* 删前一个词 */
        case VK_DELETE: delWordFwd(); return;                   /* 删后一个词 */
        case VK_UP:    moveLines(-1); return;
        case VK_DOWN:  moveLines(1); return;
        default: return;
        }
    }

    switch (key) {
    case VK_LEFT:
        moveTo((hasSel && !shift) ? from : std::max(0, e.caret - 1));
        return;
    case VK_RIGHT:
        moveTo((hasSel && !shift) ? to : std::min(len, e.caret + 1));
        return;
    case VK_HOME: {
        int ls = 0, le = len;
        editLineRange(id, e, &ls, &le);
        moveTo(ls);                                        /* 行首 */
        return;
    }
    case VK_END: {
        int ls = 0, le = len;
        editLineRange(id, e, &ls, &le);
        moveTo(le);                                        /* 行尾 */
        return;
    }
    case VK_UP: case VK_DOWN:
        if (e.multiline) moveLines(key == VK_UP ? -1 : 1);
        return;
    case VK_PRIOR: case VK_NEXT: {                         /* PageUp / PageDown：翻一屏 */
        if (!e.multiline) return;
        int vis = 3;
        RECT vr;
        if (hotRect(id, &vr)) {
            int vh = (vr.bottom - vr.top) - PX(13);
            vis = vh / editLineH(e);
            if (vis < 1) vis = 1;
        }
        moveLines(key == VK_PRIOR ? -vis : vis);
        return;
    }
    case VK_BACK:
        if (hasSel) deleteRange(from, to);
        else if (e.caret > 0) deleteRange(e.caret - 1, e.caret);
        return;
    case VK_DELETE:
        if (shift) { cutSel(); return; }                   /* Shift+Delete = 剪切 */
        if (hasSel) deleteRange(from, to);
        else if (e.caret < len) deleteRange(e.caret, e.caret + 1);
        return;
    case VK_RETURN:
        if (e.multiline) {
            editPushUndo(e);
            int at = e.caret;
            if (hasSel) { e.text.erase(from, to - from); at = from; }
            e.text.insert(e.text.begin() + at, L'\n');
            e.caret = at + 1;
            e.anchor = -1;
        }
        return;
    default:
        return;
    }
}

void editChar(int id, Edit &e, wchar_t ch)
{
    if ((ch < 32 && !(e.multiline && ch == L'\n')) || ch == 127) return;
    if (e.kind == ED_NUM && (ch < L'0' || ch > L'9')) return;
    int from = e.caret, to = e.caret;
    if (e.anchor >= 0 && e.anchor != e.caret) {
        from = std::min(e.anchor, e.caret);
        to = std::max(e.anchor, e.caret);
    }
    if (e.maxLen > 0 && (int)e.text.size() - (to - from) >= e.maxLen) return;
    editPushUndo(e);
    if (from != to) e.text.erase(from, to - from);
    e.text.insert(e.text.begin() + from, ch);
    e.caret = from + 1;
    e.anchor = -1;
    (void)id;
}

void editPaste(int id, Edit &e)
{
    (void)id;
    if (!OpenClipboard(g_hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        wchar_t *p = (wchar_t *)GlobalLock(h);
        if (p) {
            std::wstring s = p;
            GlobalUnlock(h);
            std::wstring clean;
            for (wchar_t c : s) {
                if (e.multiline) { if (c == L'\r') continue; clean.push_back(c); }
                else if (c == L'\r' || c == L'\n' || c == L'\t') clean.push_back(L' ');
                else clean.push_back(c);
            }
            if (e.kind == ED_NUM) {
                clean.clear();
                for (wchar_t c : s) if (c >= L'0' && c <= L'9') clean.push_back(c);
            }
            int from = e.caret, to = e.caret;
            if (e.anchor >= 0 && e.anchor != e.caret) {
                from = std::min(e.anchor, e.caret);
                to = std::max(e.anchor, e.caret);
            }
            int after = (int)e.text.size() - (to - from);
            if (e.maxLen > 0) {
                /* 粘贴同样受 maxLen 限制：宽/高输入框只能留 5 位数字 */
                int room = e.maxLen - after;
                if (room < 0) room = 0;
                if ((int)clean.size() > room) clean.resize(room);
            }
            if (clean.empty() && from == to) { e.caret = from; e.anchor = -1; }
            else {
                editPushUndo(e);
                if (to > from) e.text.erase(from, to - from);
                if (!clean.empty()) e.text.insert(e.text.begin() + from, clean.begin(), clean.end());
                e.caret = from + (int)clean.size();
                e.anchor = -1;
            }
        }
    }
    CloseClipboard();
}

static int editPosFromPoint(Edit &e, int id, int x, int y)
{
    RECT box;
    if (!hotRect(id, &box)) return e.caret;
    RECT inner = box;
    inner.left += PX(10); inner.right -= PX(10);
    if (e.multiline) inner.top += PX(7);

    int lineH = editLineH(e);
    int wrapW = e.multiline ? inner.right - inner.left : 0;
    std::vector<VLine> lines;
    doLayout(e, wrapW, lines, lineH);

    int wantLine = 0;
    if (e.multiline) {
        wantLine = e.scroll + (y - inner.top) / lineH;
        if (y < inner.top) wantLine = e.scroll;
    }
    if (wantLine < 0) wantLine = 0;
    if (wantLine >= (int)lines.size()) wantLine = (int)lines.size() - 1;
    const VLine &v = lines[wantLine];
    int localX = x - inner.left + (e.multiline ? 0 : e.scroll);

    int best = v.start, bestd = 1 << 30;
    for (int i = v.start; i <= v.end; i++) {
        int w = 0;
        if (i > v.start) measureRun(&e.text[v.start], i - v.start, &w);
        int d = abs(w - localX);
        if (d < bestd) { bestd = d; best = i; }
    }
    return best;
}

void editClick(int id, Edit &e, int x, int y, BOOL extend)
{
    int oldCaret = e.caret;
    int best = editPosFromPoint(e, id, x, y);
    if (extend) {
        if (e.anchor < 0 || e.anchor == oldCaret) e.anchor = oldCaret;
    } else {
        /* 普通点击：锚点落在点击处，随后按住拖动即可拉选范围 */
        e.anchor = best;
    }
    e.caret = best;
}

void editDragTo(int id, Edit &e, int x, int y)
{
    if (e.anchor < 0) e.anchor = e.caret;
    e.caret = editPosFromPoint(e, id, x, y);
    if (e.anchor == e.caret) e.anchor = -1;
}

/* 双击选中一个词（连续非空白字符；链接/路径会被整段选中） */
void editSelectWord(int id, Edit &e, int x, int y)
{
    int p = editPosFromPoint(e, id, x, y);
    int n = (int)e.text.size();
    if (p > n) p = n;
    auto isWordChar = [](wchar_t c) {
        return !(c == L' ' || c == L'\t' || c == L'\r' || c == L'\n');
    };
    int a = p, b = p;
    while (a > 0 && isWordChar(e.text[a - 1])) a--;
    while (b < n && isWordChar(e.text[b])) b++;
    if (a == b) { e.anchor = -1; e.caret = p; }
    else { e.anchor = a; e.caret = b; }
}

/* 多行输入框滚轮翻行 */
void editWheel(int id, Edit &e, int delta)
{
    if (!e.multiline) return;
    RECT box;
    if (!hotRect(id, &box)) return;
    int lineH = editLineH(e);
    RECT inner = box;
    inner.left += PX(10);
    inner.right -= PX(10);
    inner.top += PX(7);
    inner.bottom -= PX(6);
    int viewH = inner.bottom - inner.top;
    if (viewH < lineH) return;
    std::vector<VLine> lines;
    doLayout(e, inner.right - inner.left, lines, lineH);
    int visible = viewH / lineH;
    if (visible < 1) visible = 1;
    int maxFirst = (int)lines.size() - visible;
    if (maxFirst < 0) maxFirst = 0;
    e.scroll += (delta > 0 ? -1 : 1);
    if (e.scroll < 0) e.scroll = 0;
    if (e.scroll > maxFirst) e.scroll = maxFirst;
}

void editBlur(int id, Edit &e)
{
    (void)id;
    if (e.kind != ED_NUM) return;
    int v = _wtoi(e.text.c_str());
    if (v < 1) v = (id == ID_ED_IMG_W) ? 340 : 185;
    if (v > 20000) v = 20000;
    wchar_t buf[16];
    swprintf(buf, 16, L"%d", v);
    e.text = buf;
    e.caret = (int)e.text.size();
}

// ------------------------------------------------------------------ 基础控件

void drawChip(RECT r, const wchar_t *label, int state)
{
    rrFill(r, r.bottom - r.top, ARGB(12, 255, 255, 255), ARGB(12, 255, 255, 255));
    rrStroke(r, r.bottom - r.top, 1, ARGB(18, 255, 255, 255));
    DWORD c = g_th.sub;
    if (state == 1) c = ARGB(255, 126, 224, 160);
    if (state == 2) c = ARGB(255, 255, 157, 157);
    RECT t = r;
    t.left += PX(10);
    t.right -= PX(4);
    txt(t, label, c, fChip, DT_LEFT | DT_VCENTER);
}

void drawButton(int id, RECT r, const wchar_t *label, int style, BOOL enabled, int icon)
{
    BOOL hover = (g_hover == id);
    BOOL press = (g_pressId == id);
    int rad = PX(9);
    DWORD textColor = g_th.text;
    (void)icon;

    if (style == BTN_ACCENT) {
        DWORD a0 = ARGB(215, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent));
        DWORD a1 = ARGB(190, 255, 255, 255);
        if (hover) { a0 = ARGB(240, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)); }
        rrFill(r, rad, a0, ARGB(150, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        rrStroke(r, rad, 1, ARGB(120, 255, 255, 255));
        textColor = ARGB(255, 18, 20, 25);
        (void)a1;
    } else if (style == BTN_DANGER) {
        rrFill(r, rad, ARGB(40, 255, 100, 100), ARGB(40, 255, 100, 100));
        rrStroke(r, rad, 1, ARGB(64, 255, 100, 100));
        textColor = ARGB(255, 255, 157, 157);
        if (hover && enabled) rrFill(r, rad, ARGB(70, 255, 100, 100), ARGB(70, 255, 100, 100));
    } else { /* ghost / icon */
        rrFill(r, rad, hover ? ARGB(26, 255, 255, 255) : ARGB(13, 255, 255, 255),
                        hover ? ARGB(26, 255, 255, 255) : ARGB(13, 255, 255, 255));
        rrStroke(r, rad, 1, ARGB(22, 255, 255, 255));
    }

    if (!enabled) {
        /* 禁用态：整体压暗 */
        rectFill(r.left, r.top, r.right - r.left, r.bottom - r.top, ARGB(60, 0, 0, 0));
        textColor = ARGB(255, 120, 124, 136);
    }
    if (press) rectFill(r.left, r.top, r.right - r.left, r.bottom - r.top, ARGB(30, 0, 0, 0));

    if (icon && style == BTN_ICON) {
        /* 文件夹图形 */
        int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        int w = PX(14), h = PX(11);
        RECT fb = { cx - w / 2, cy - h / 2 + PX(1), cx + w / 2, cy + h / 2 };
        rrFill(fb, PX(2), textColor, textColor);
        rectFill(cx - w / 2, cy - h / 2 - PX(2), PX(5), PX(3), textColor);
        rectFill(fb.left + PX(1), fb.top + PX(1), w - PX(1), PX(1), ARGB(90, 0, 0, 0));
    } else if (label && *label) {
        RECT t = r;
        t.left += PX(10); t.right -= PX(10);
        txt(t, label, textColor, fBtn, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    }
    hotAdd(id, r);
}

void drawCheckbox(int id, int x, int y, BOOL *v, const wchar_t *label)
{
    int box = PX(16);
    RECT r = { x, y + PX(3), x + box, y + PX(3) + box };
    rrFill(r, PX(5), *v ? g_accent : ARGB(76, 0, 0, 0), *v ? g_accent : ARGB(76, 0, 0, 0));
    rrStroke(r, PX(5), 1, *v ? ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent))
                            : ARGB(70, 255, 255, 255));
    if (*v) {
        int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        /* 对勾：从左上到中下，再拉到右上 */
        int th = PX(2), col = ARGB(255, 16, 18, 24);
        int x0 = cx - PX(4), y0 = cy;
        int x1 = cx - PX(1), y1 = cy + PX(3);
        int x2 = cx + PX(4), y2 = cy - PX(4);
        int dx = abs(x1 - x0), dy = abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx - dy;
        for (;;) {
            rectFill(x0 - th / 2, y0 - th / 2, th, th, col);
            if (x0 == x1 && y0 == y1) break;
            int e2 = 2 * err;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 < dx) { err += dx; y0 += sy; }
        }
        dx = abs(x2 - x1); dy = abs(y2 - y1); sx = x1 < x2 ? 1 : -1; sy = y1 < y2 ? 1 : -1; err = dx - dy;
        for (;;) {
            rectFill(x1 - th / 2, y1 - th / 2, th, th, col);
            if (x1 == x2 && y1 == y2) break;
            int e2 = 2 * err;
            if (e2 > -dy) { err -= dy; x1 += sx; }
            if (e2 < dx) { err += dx; y1 += sy; }
        }
    }
    {
        RECT t = { r.right + PX(8), y - PX(2), r.right + PX(8) + textW(fSmall, label) + PX(6), y + PX(26) };
        txt(t, label, g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
        RECT hot = { x, y - PX(4), t.right, y + PX(24) };
        hotAdd(id, hot);
    }
}

void drawSelect(int id, RECT r, const std::vector<std::wstring> &items, int sel)
{
    BOOL hover = (g_hover == id);
    rrFill(r, PX(9), hover ? ARGB(84, 0, 0, 0) : g_th.field,
                      hover ? ARGB(84, 0, 0, 0) : g_th.field);
    rrStroke(r, PX(9), 1, g_th.fieldEdge);
    RECT t = r;
    t.left += PX(10);
    t.right -= PX(24);
    txt(t, (sel >= 0 && sel < (int)items.size()) ? items[sel].c_str() : L"", g_th.fieldText, fSmall,
        DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    /* 右下小三角 */
    {
        int cx = r.right - PX(13), cy = (r.top + r.bottom) / 2;
        for (int i = 0; i < PX(4); i++)
            rectFill(cx - PX(4) + i, cy - PX(2) + i, (PX(4) - i) * 2, 1, g_th.sub);
    }
    hotAdd(id, r);
}

void drawProgress(RECT track, double pct)
{
    rrFill(track, track.bottom - track.top, ARGB(130, 0, 0, 0), ARGB(130, 0, 0, 0));
    rrStroke(track, track.bottom - track.top, 1, ARGB(34, 255, 255, 255));
    if (pct > 0) {
        RECT f = track;
        f.right = track.left + (int)((track.right - track.left) * pct / 100.0);
        if (f.right - f.left < PX(6)) f.right = f.left + PX(6);
        if (f.right > track.right) f.right = track.right;
        int rad = (track.bottom - track.top) / 2;
        rrFill(f, rad, ARGB(210, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)),
                     ARGB(150, 240, 170, 200));
        rrStroke(f, rad, 1, ARGB(70, 255, 255, 255));
    }
}

void drawScrollThumb(RECT track, int contentH, int viewH, int offset)
{
    if (contentH <= viewH) return;
    int thumbH = (int)((float)(track.bottom - track.top) * viewH / contentH);
    if (thumbH < PX(30)) thumbH = PX(30);
    int travel = (track.bottom - track.top) - thumbH;
    int maxOff = contentH - viewH;
    int y = track.top + (maxOff > 0 ? (int)((float)travel * offset / maxOff) : 0);
    RECT th = { track.left, y, track.right, y + thumbH };
    rrFill(track, PX(2), ARGB(22, 255, 255, 255), ARGB(22, 255, 255, 255));
    rrFill(th, PX(2), ARGB(120, 255, 255, 255), ARGB(120, 255, 255, 255));
}

// ------------------------------------------------------------------ 布局

static void computeLayout(RECT rc)
{
    L.rc = rc;
    L.ch = PX(44);
    L.gap = PX(10);
    L.padX = PX(16);

    int maxW = PX(1080);
    int w = rc.right - L.padX * 2;
    if (w > maxW) w = maxW;
    int x0 = (rc.right - w) / 2;
    int y = L.ch + PX(4);

    std::vector<std::wstring> tabs = { L"B站", L"抖音", L"快手", L"小红书", L"网页抓取" };
    int segW = PX(24);
    for (const auto &t : tabs) segW += textW(fBtn, t.c_str()) + PX(42);
    int segH = PX(40);
    RECT seg = { rc.right / 2 - segW / 2, y, rc.right / 2 + segW / 2, y + segH };
    L.seg = seg;
    y += segH + L.gap;

    int urlH = PX(14) + PX(22) + PX(96) + PX(14);
    L.urlCard = (RECT){ x0, y, x0 + w, y + urlH };
    L.urlField = (RECT){ x0 + PX(16), y + PX(14) + PX(22), x0 + w - PX(16), y + PX(14) + PX(22) + PX(96) };
    y += urlH + L.gap;

    int setH = PX(14) + PX(34) + PX(10) + PX(30) + PX(10) + PX(16) + PX(14);
    L.setCard = (RECT){ x0, y, x0 + w, y + setH };
    y += setH + L.gap;

    int actH = PX(14) + PX(10) + PX(12) + PX(34) + PX(14);
    L.actCard = (RECT){ x0, y, x0 + w, y + actH };
    L.progress = (RECT){ x0 + PX(16), y + PX(14), x0 + w - PX(16), y + PX(14) + PX(10) };
    L.statusText = (RECT){ x0 + PX(16), y + PX(14) + PX(10) + PX(12), x0 + w - PX(16), y + actH - PX(14) };
    y += actH + L.gap;

    int logBottom = rc.bottom - PX(16);
    int logTop = y;
    if (logBottom - logTop < PX(150)) logBottom = logTop + PX(150);
    L.logCard = (RECT){ x0, logTop, x0 + w, logBottom };
    L.logView = (RECT){ x0 + PX(16), logTop + PX(14) + PX(22), x0 + w - PX(16), logBottom - PX(14) };
}

// ------------------------------------------------------------------ 绘制：标题栏

static void drawLogo(int x, int y, int sz)
{
    /* 闪电标记：圆角底 + 折线闪电 */
    RECT r = { x, y, x + sz, y + sz };
    rrFill(r, PX(8), ARGB(46, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)),
                    ARGB(16, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
    rrStroke(r, PX(8), 1, ARGB(60, 255, 255, 255));
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    int u = sz / 10;
    /* 闪电折线：上段斜下 + 中段横 + 下段斜下 */
    for (int i = 0; i < u * 5; i++) {
        int px = cx + u * 2 - i;
        int py = cy - u * 4 + i;
        rectFill(px, py, u + 1, u + 1, ARGB(255, 236, 240, 255));
    }
    for (int i = 0; i < u * 6; i++) {
        int px = cx - u * 3 + i;
        int py = cy + u * 2 - i;
        rectFill(px, py, u + 1, u + 1, ARGB(255, 236, 240, 255));
    }
    rectFill(cx - u * 2, cy - u, u * 4, u * 2, ARGB(255, 236, 240, 255));
}

static void paintTitleBar(void)
{
    int h = L.ch;
    RECT bar = { 0, 0, L.rc.right, h };
    int bw = PX(40);
    int bx = L.rc.right - bw * 3 - PX(6);
    BOOL maxed = IsZoomed(g_hwnd);

    rrFill(bar, 0, ARGB(3, 255, 255, 255), ARGB(3, 255, 255, 255));
    rectFill(0, h - 1, L.rc.right, 1, ARGB(12, 255, 255, 255));

    /* 品牌 */
    {
        int sz = PX(30);
        drawLogo(PX(16), (h - sz) / 2, sz);
        RECT t = { PX(16) + sz + PX(10), 0, PX(16) + sz + PX(10) + PX(120), h };
        txt(t, L"闪电下载", g_th.text, fBold, DT_LEFT | DT_VCENTER);
        RECT s = { t.right, 0, t.right + PX(120), h };
        txt(s, L"B站 / 抖音", g_th.faint, fTiny, DT_LEFT | DT_VCENTER);
    }

    /* 状态胶囊 + 窗口按钮 */
    {
        wchar_t ytv[64], ffv[64];
        swprintf(ytv, 64, L"%ls yt-dlp %ls", g_ytdlpOk ? L"●" : L"●",
                 g_ytdlpOk ? g_ytdlpVer.c_str() : L"未找到");
        swprintf(ffv, 64, L"● ffmpeg%ls", g_ffmpegOk ? L"" : L" 未找到");
        int cw = textW(fChip, ytv) + PX(26);
        int cw2 = textW(fChip, ffv) + PX(26);
        RECT c1 = { bx - PX(12) - cw2 - PX(6) - cw, h / 2 - PX(11), bx - PX(12) - cw2 - PX(6), h / 2 + PX(11) };
        RECT c2 = { bx - PX(12) - cw2, h / 2 - PX(11), bx - PX(12), h / 2 + PX(11) };
        drawChip(c1, ytv, g_ytdlpOk ? 1 : 2);
        drawChip(c2, ffv, g_ffmpegOk ? 1 : 2);
    }

    {
        RECT b = { bx, h / 2 - PX(13), bx + bw, h / 2 + PX(13) };
        if (g_hover == ID_MIN) rrFill(b, PX(6), g_th.hover, g_th.hover);
        rectFill((b.left + b.right) / 2 - PX(5), (b.top + b.bottom) / 2, PX(10), PX(1), g_th.text);
        hotAdd(ID_MIN, b);
    }
    {
        RECT b = { bx + bw, h / 2 - PX(13), bx + bw * 2, h / 2 + PX(13) };
        if (g_hover == ID_MAX) rrFill(b, PX(6), g_th.hover, g_th.hover);
        if (maxed) {
            RECT s = { (b.left + b.right) / 2 - PX(4), (b.top + b.bottom) / 2 - PX(5), (b.left + b.right) / 2 + PX(4), (b.top + b.bottom) / 2 + PX(3) };
            rrStroke(s, PX(2), 1, g_th.text);
            RECT a = { (b.left + b.right) / 2 - PX(5), (b.top + b.bottom) / 2 - PX(3), (b.left + b.right) / 2 + PX(3), (b.top + b.bottom) / 2 + PX(5) };
            rrStroke(a, PX(2), 1, g_th.text);
        } else {
            RECT a = { (b.left + b.right) / 2 - PX(5), (b.top + b.bottom) / 2 - PX(5), (b.left + b.right) / 2 + PX(5), (b.top + b.bottom) / 2 + PX(5) };
            rrStroke(a, PX(2), 1, g_th.text);
        }
        hotAdd(ID_MAX, b);
    }
    {
        RECT b = { bx + bw * 2, h / 2 - PX(13), bx + bw * 3, h / 2 + PX(13) };
        DWORD red = AHEX(235, 0xE84A4A);
        if (g_hover == ID_CLOSE) rrFill(b, PX(6), red, red);
        DWORD gc = (g_hover == ID_CLOSE) ? ARGB(255, 255, 255, 255) : g_th.text;
        int cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2, t = PX(5);
        for (int i = 0; i <= t; i++) {
            rectFill(cx - t + i, cy - t + i, PX(1) + 1, PX(1) + 1, gc);
            rectFill(cx + t - i, cy - t + i, PX(1) + 1, PX(1) + 1, gc);
            rectFill(cx - t + i, cy + t - i, PX(1) + 1, PX(1) + 1, gc);
            rectFill(cx + t - i, cy + t - i, PX(1) + 1, PX(1) + 1, gc);
        }
        hotAdd(ID_CLOSE, b);
    }
}

// ------------------------------------------------------------------ 绘制：主体

static void paintSegmented(void)
{
    RECT r = L.seg;
    rrFill(r, PX(12), ARGB(76, 0, 0, 0), ARGB(76, 0, 0, 0));
    rrStroke(r, PX(12), 1, ARGB(18, 255, 255, 255));
    std::vector<std::wstring> names = { L"B站", L"抖音", L"快手", L"小红书", L"网页抓取" };
    int n = (int)names.size();
    int x = r.left + PX(4);
    int width = r.right - PX(4) - x;
    int unit = width / n;
    int extra = width - unit * n;
    int i;

    for (i = 0; i < n; i++) {
        int w = unit + (i < extra ? 1 : 0);
        RECT s = { x, r.top + PX(4), x + w, r.bottom - PX(4) };
        DWORD pc = PLATFORM_COLORS[i];
        if (i == g_platform) {
            rrFill(s, PX(9), ARGB(56, R_OF(pc), G_OF(pc), B_OF(pc)),
                            ARGB(10, R_OF(pc), G_OF(pc), B_OF(pc)));
            rrStroke(s, PX(9), 1, ARGB(100, R_OF(pc), G_OF(pc), B_OF(pc)));
            rrGlow(s, PX(9), PX(12), ARGB(40, R_OF(pc), G_OF(pc), B_OF(pc)), 0);
            txt(s, names[i].c_str(), pc, fBold, DT_CENTER | DT_VCENTER);
        } else {
            if (g_hover == ID_SEG0 + i) rrFill(s, PX(9), g_th.hover, g_th.hover);
            txt(s, names[i].c_str(), g_th.faint, fBody, DT_CENTER | DT_VCENTER);
        }
        hotAdd(ID_SEG0 + i, s);
        x += w;
    }
}

static void cardPanel(RECT r)
{
    glassPanel(r, PX(14), g_th.panelT, g_th.panelB, g_th.panelEdge, TRUE, 0);
}

static void paintUrlCard(void)
{
    cardPanel(L.urlCard);
    RECT t = { L.urlCard.left + PX(16), L.urlCard.top + PX(14),
               L.urlCard.right - PX(16), L.urlCard.top + PX(14) + PX(20) };
    txt(t, L"视频链接（每行一个，支持批量）", g_th.sub, fSection, DT_LEFT | DT_VCENTER);
    editDraw(ID_ED_URL, g_edUrl, L.urlField, fMono, g_focusEdit == ID_ED_URL);
}

static void paintSettingsCard(void)
{
    std::vector<std::wstring> qualities(QUALITY_NAMES, QUALITY_NAMES + 6);
    std::vector<std::wstring> threads;
    for (int i = 0; i < 6; i++) {
        wchar_t b[32];
        if (THREAD_COUNTS[i] == 8) swprintf(b, 32, L"8 线程（推荐）");
        else swprintf(b, 32, L"%d 线程", THREAD_COUNTS[i]);
        threads.push_back(b);
    }
    RECT card = L.setCard;
    int x = card.left + PX(16);
    int y = card.top + PX(14);
    int h = PX(34);

    txtClip((RECT){ x, y, x + textW(fSmall, L"画质") + PX(2), y + h }, L"画质", g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
    x += textW(fSmall, L"画质") + PX(10);

    RECT qsel = { x, y, x + PX(172), y + PX(32) };
    drawSelect(ID_SEL_QUALITY, qsel, qualities, g_qualityIdx);
    x = qsel.right + PX(14);

    txtClip((RECT){ x, y, x + textW(fSmall, L"多线程") + PX(2), y + h }, L"多线程", g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
    x += textW(fSmall, L"多线程") + PX(10);
    RECT tsel = { x, y, x + PX(130), y + PX(32) };
    drawSelect(ID_SEL_THREADS, tsel, threads, g_threadsIdx);
    x = tsel.right + PX(14);

    txtClip((RECT){ x, y, x + textW(fSmall, L"保存到") + PX(2), y + h }, L"保存到", g_th.sub, fSmall, DT_LEFT | DT_VCENTER);
    x += textW(fSmall, L"保存到") + PX(10);

    RECT pick = { card.right - PX(16) - PX(74), y + PX(1), card.right - PX(16), y + PX(1) + PX(32) };
    RECT openBtn = { pick.left - PX(8) - PX(34), pick.top, pick.left - PX(8), pick.bottom };
    RECT outField = { x, pick.top, openBtn.left - PX(10), pick.bottom };
    if (outField.right < outField.left + PX(80)) outField.right = outField.left + PX(80);
    editDraw(ID_ED_OUT, g_edOut, outField, fBody, g_focusEdit == ID_ED_OUT);
    drawButton(ID_BTN_PICK, pick, L"浏览…", BTN_GHOST, TRUE, 0);
    drawButton(ID_BTN_OPEN1, openBtn, L"", BTN_ICON, TRUE, 1);

    /* 第二行 */
    int y2 = card.top + PX(14) + PX(34) + PX(10);
    int cx = card.left + PX(16);
    drawCheckbox(ID_CHK_SUBS, cx, y2 + PX(2), &g_subs, L"下载字幕（中文）");
    cx = cx + PX(16) + PX(8) + textW(fSmall, L"下载字幕（中文）") + PX(26);
    drawCheckbox(ID_CHK_IMAGES, cx, y2 + PX(2), &g_images, L"下载图片");
    cx = cx + PX(16) + PX(8) + textW(fSmall, L"下载图片") + PX(14);

    /* 图片尺寸阈值内联框 */
    {
        int bh = PX(26);
        int lw = PX(52);
        RECT box = { cx, y2 + PX(1), cx + PX(8) + textW(fTiny, L"宽 >") + PX(5) + lw + PX(6) + textW(fTiny, L"高 >") + PX(5) + lw + PX(4) + textW(fTiny, L"px") + PX(8),
                     y2 + PX(1) + bh };
        rrFill(box, PX(8), ARGB(56, 0, 0, 0), ARGB(56, 0, 0, 0));
        rrStroke(box, PX(8), 1, ARGB(18, 255, 255, 255));
        int ix = box.left + PX(8);
        txtClip((RECT){ ix, box.top, ix + textW(fTiny, L"宽 >") + PX(2), box.bottom }, L"宽 >", g_th.faint, fTiny, DT_LEFT | DT_VCENTER);
        ix += textW(fTiny, L"宽 >") + PX(5);
        RECT f1 = { ix, box.top + PX(3), ix + lw, box.bottom - PX(3) };
        editDraw(ID_ED_IMG_W, g_edW, f1, fSmall, g_focusEdit == ID_ED_IMG_W);
        ix = f1.right + PX(6);
        txtClip((RECT){ ix, box.top, ix + textW(fTiny, L"高 >") + PX(2), box.bottom }, L"高 >", g_th.faint, fTiny, DT_LEFT | DT_VCENTER);
        ix += textW(fTiny, L"高 >") + PX(5);
        RECT f2 = { ix, box.top + PX(3), ix + lw, box.bottom - PX(3) };
        editDraw(ID_ED_IMG_H, g_edH, f2, fSmall, g_focusEdit == ID_ED_IMG_H);
        ix = f2.right + PX(4);
        txtClip((RECT){ ix, box.top, ix + textW(fTiny, L"px") + PX(2), box.bottom }, L"px", g_th.faint, fTiny, DT_LEFT | DT_VCENTER);
    }

    /* 右侧 Cookie 按钮 + 状态 */
    {
        wchar_t st[128];
        int state = 0;
        if (g_cookie.valid && g_cookie.hasLogin) {
            swprintf(st, 128, L"已导入 · %d/%d 登录态", g_cookie.ok, g_cookie.total);
            state = 1;
        } else if (g_cookie.valid && g_cookie.ok > 0) {
            swprintf(st, 128, L"%d/%d 解开但无登录态", g_cookie.ok, g_cookie.total);
            state = 2;
        } else {
            swprintf(st, 128, L"未导入");
            state = 2;
        }
        int sw = textW(fTiny, st);
        RECT stRect = { card.right - PX(16) - sw, y2, card.right - PX(16), y2 + PX(28) };
        RECT btn = { stRect.left - PX(10) - PX(116), y2, stRect.left - PX(10), y2 + PX(30) };
        drawButton(ID_BTN_COOKIE, btn, L"导入 Cookie", BTN_GHOST, TRUE, 0);
        txtClip(stRect, st, state == 1 ? ARGB(255, 126, 224, 160) : g_th.faint, fTiny, DT_RIGHT | DT_VCENTER);
    }

    /* 提示行 */
    {
        const wchar_t *hint;
        switch (g_platform) {
        case PLAT_BILI: hint = L"B站 1080p60 / 4K 需大会员，导入 Cookie 可下载 1080p 免费画质"; break;
        case PLAT_DOUYIN: hint = L"抖音需登录 Cookie 才能下载无水印视频"; break;
        case PLAT_KUAISHOU: hint = L"快手需登录 Cookie 才能下载，链接格式 /short-video/{id}"; break;
        case PLAT_XHS: hint = L"小红书需登录 Cookie，支持视频笔记和图文笔记"; break;
        default: hint = L"通用抓取：扫描页面 video 标签、iframe、CDN 视频请求，无需登录"; break;
        }
        RECT t = { card.left + PX(16), card.bottom - PX(14) - PX(16), card.right - PX(16), card.bottom - PX(14) };
        txtClip(t, hint, g_th.faint, fTiny, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }
}

static void paintActionCard(void)
{
    cardPanel(L.actCard);
    drawProgress(L.progress, g_progress);

    RECT row = L.statusText;
    RECT start = { row.right - PX(112), row.top, row.right, row.bottom };
    RECT stop = { start.left - PX(10) - PX(78), row.top, start.left - PX(10), row.bottom };
    RECT open2 = { stop.left - PX(10) - PX(126), row.top, stop.left - PX(10), row.bottom };
    RECT st = { row.left, row.top, open2.left - PX(10), row.bottom };

    txtClip(st, g_statusText.c_str(), g_th.sub, fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);

    drawButton(ID_BTN_OPEN2, open2, L"打开下载目录", BTN_GHOST, TRUE, 0);
    drawButton(ID_BTN_STOP, stop, L"停止", BTN_DANGER, g_downloading, 0);
    drawButton(ID_BTN_START, start, g_downloading ? L"下载中…" : L"开始下载", BTN_ACCENT, !g_downloading, 0);
}

static void paintLogCard(void)
{
    cardPanel(L.logCard);
    RECT t = { L.logCard.left + PX(16), L.logCard.top + PX(14), L.logCard.right - PX(16), L.logCard.top + PX(14) + PX(20) };
    txt(t, L"运行日志", g_th.sub, fSection, DT_LEFT | DT_VCENTER);
    {
        RECT hint = { t.left, t.top, t.right - PX(2), t.bottom };
        txt(hint, L"拖动选择  Ctrl+C / 右键复制", g_th.faint, fTiny, DT_RIGHT | DT_VCENTER);
    }

    RECT v = L.logView;
    rrFill(v, PX(10), ARGB(90, 0, 0, 0), ARGB(90, 0, 0, 0));
    rrStroke(v, PX(10), 1, ARGB(16, 255, 255, 255));

    int lineH = PX(18);
    int pad = PX(10);
    int viewH = v.bottom - v.top - pad * 2;
    int rows = viewH / lineH;
    int total = (int)g_log.size();

    /* 长行按像素宽度折行，避免 URL / 路径被右侧裁掉 */
    struct LRow { std::wstring s; DWORD c; };
    std::vector<LRow> all;
    int maxW = v.right - PX(8) - (v.left + pad);
    HGDIOBJ oldF = SelectObject(g_dc, fMonoSm);
    g_logFlat.clear();
    g_logSpan.clear();
    for (int i = 0; i < total; i++) {
        DWORD c = ARGB(235, 236, 240, 248);
        switch (g_log[i].kind) {
        case LK_DIM: c = g_th.faint; break;
        case LK_WARN: c = ARGB(255, 255, 196, 107); break;
        case LK_OK: c = ARGB(255, 126, 224, 160); break;
        case LK_FAIL: c = ARGB(255, 255, 157, 157); break;
        case LK_ACCENT: c = ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)); break;
        default: c = ARGB(235, 236, 240, 248); break;
        }
        const std::wstring &s = g_log[i].text;
        int base = (int)g_logFlat.size();
        g_logFlat += s;
        g_logFlat.push_back(L'\n');
        if (s.empty()) {
            LRow z = { L"", c };
            all.push_back(z);
            LogRowSpan sp = { base, base };
            g_logSpan.push_back(sp);
            continue;
        }
        size_t p = 0, start = 0, end = 0;
        while (p < s.size()) {
            size_t q = p;
            int w = 0;
            while (q < s.size()) {
                int cw = logCharW(s[q]);
                if (w + cw > maxW && q > p) break;
                w += cw;
                q++;
            }
            LRow z = { s.substr(p, q - p), c };
            all.push_back(z);
            LogRowSpan sp = { base + (int)p, base + (int)q };
            g_logSpan.push_back(sp);
            (void)start; (void)end;
            p = q;
        }
    }

    /* 选区像素范围：在 fMonoSm 选中的状态下量宽 */
    int selA = -1, selB = -1;
    if (logHasSel()) {
        selA = std::min(g_logSelAnchor, g_logSelCaret);
        selB = std::max(g_logSelAnchor, g_logSelCaret);
        if (selB > (int)g_logFlat.size()) selB = (int)g_logFlat.size();
        if (selA >= selB) selA = selB = -1;
    }
    std::vector<int> hlX0(all.size(), 0), hlX1(all.size(), 0);
    if (selA >= 0) {
        for (size_t i = 0; i < all.size() && i < g_logSpan.size(); i++) {
            const LogRowSpan &sp = g_logSpan[i];
            int a = std::max(selA, sp.start), b = std::min(selB, sp.end);
            if (b <= a) continue;
            int xa = 0, xb = 0;
            for (int k = sp.start; k < a && k < (int)g_logFlat.size(); k++) xa += logCharW(g_logFlat[k]);
            for (int k = sp.start; k < b && k < (int)g_logFlat.size(); k++) xb += logCharW(g_logFlat[k]);
            hlX0[i] = xa;
            hlX1[i] = xb;
        }
    }
    SelectObject(g_dc, oldF);

    int nrows = (int)all.size();
    g_logRows = nrows;
    int maxScroll = nrows - rows;
    if (maxScroll < 0) maxScroll = 0;
    if (g_logScroll > maxScroll) g_logScroll = maxScroll;
    int bottom = nrows - g_logScroll;
    if (bottom < 0) bottom = 0;
    int first = bottom - rows;
    if (first < 0) first = 0;
    if (bottom > nrows) bottom = nrows;

    HRGN rg = CreateRectRgn(v.left + PX(2), v.top + PX(2), v.right - PX(2), v.bottom - PX(2));
    SelectClipRgn(g_dc, rg);
    for (int i = first; i < bottom; i++) {
        int y = v.top + pad + (i - first) * lineH;
        if (hlX1[i] > hlX0[i]) {
            rectFill(v.left + pad + hlX0[i], y, hlX1[i] - hlX0[i], lineH,
                     ARGB(90, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        }
        RECT r = { v.left + pad, y, v.right - PX(8), y + lineH };
        txtClip(r, all[i].s.c_str(), all[i].c, fMonoSm, DT_LEFT | DT_VCENTER);
    }
    SelectClipRgn(g_dc, NULL);
    DeleteObject(rg);

    /* 滚动条 */
    {
        RECT track = { v.right - PX(6), v.top + pad, v.right - PX(3), v.bottom - pad };
        int contentH = nrows * lineH;
        drawScrollThumb(track, contentH, viewH, g_logScroll * lineH);
    }
    hotAdd(ID_LOG, v);
}

void paintAll(HWND hwnd)
{
    HDC dc;
    PAINTSTRUCT ps;
    RECT rc, full;

    GetClientRect(hwnd, &rc);
    dc = BeginPaint(hwnd, &ps);

    ensureFramebuffer(rc.right, rc.bottom);
    uiResetHots();

    full = { 0, 0, rc.right, rc.bottom };

    if (!g_bgPx || g_bgDirty || (g_bgW != rc.right || g_bgH != rc.bottom))
        buildBackground(rc.right, rc.bottom);
    if (!g_bgPx) { EndPaint(hwnd, &ps); return; }

    g_pclip = rcIsect(ps.rcPaint, full);
    if (g_pclip.right <= g_pclip.left || g_pclip.bottom <= g_pclip.top) {
        EndPaint(hwnd, &ps);
        return;
    }

    /* 还原脏矩形范围内的背景 */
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
    computeLayout(rc);

    g_accent = PLATFORM_COLORS[g_platform];

    paintSegmented();
    paintUrlCard();
    paintSettingsCard();
    paintActionCard();
    paintLogCard();
    paintTitleBar();

    /* 按压反馈 */
    if (g_pressId) {
        RECT pr;
        if (hotRect(g_pressId, &pr)) {
            rrFill(pr, PX(8), ARGB(30, 0, 0, 0), ARGB(30, 0, 0, 0));
            hotAdd(g_pressId, pr);
        }
    }

    /* 点击涟漪 */
    if (g_rippleT < 1000 && g_rippleMaxR > 0) {
        float t = g_rippleT / 1000.0f;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        int rr = (int)(g_rippleMaxR * ease);
        int a = (int)(100.0f * (1.0f - t));
        if (rr > PX(4) && a > 0)
            circleRing(g_rippleX, g_rippleY, rr * 2, PX(2),
                       ARGB(a, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
    }

    /* 键盘焦点环 */
    if (g_focusId && g_focusEdit == 0) {
        RECT fr;
        if (hotRect(g_focusId, &fr)) {
            fr = expandR(fr, PX(3));
            rrStroke(fr, PX(10), 2, ARGB(200, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)));
        }
    }

    if (g_popup.open) paintPopup();
    if (g_modal.type) paintModal();

    clipReset();

    BitBlt(dc, g_pclip.left, g_pclip.top, g_pclip.right - g_pclip.left,
           g_pclip.bottom - g_pclip.top, g_dc, g_pclip.left, g_pclip.top, SRCCOPY);
    EndPaint(hwnd, &ps);
}

// ------------------------------------------------------------------ 下拉菜单

std::vector<std::wstring> popupItems(void)
{
    std::vector<std::wstring> threads;
    for (int i = 0; i < 6; i++) {
        wchar_t b[32];
        if (THREAD_COUNTS[i] == 8) swprintf(b, 32, L"8 线程（推荐）");
        else swprintf(b, 32, L"%d 线程", THREAD_COUNTS[i]);
        threads.push_back(b);
    }
    if (g_popup.id == ID_SEL_QUALITY) {
        std::vector<std::wstring> q(QUALITY_NAMES, QUALITY_NAMES + 6);
        return q;
    }
    if (g_popup.id == ID_SEL_THREADS)  return threads;
    return {};
}

static RECT popupRect(void)
{
    RECT anchor = g_popup.anchor;
    int itemH = PX(30);
    int h = (int)g_popup.items.size() * itemH + PX(8);
    RECT r = { anchor.left, anchor.bottom + PX(4), anchor.right, anchor.bottom + PX(4) + h };
    if (r.bottom > L.rc.bottom - PX(8)) {
        r.top = anchor.top - PX(4) - h;
        r.bottom = anchor.top - PX(4);
    }
    return r;
}

void paintPopup(void)
{
    RECT r = popupRect();
    int itemH = PX(30);
    rrGlow(r, PX(10), PX(20), ARGB(90, 0, 0, 0), PX(6));
    glassPanel(r, PX(10), ARGB(245, 24, 26, 34), ARGB(240, 18, 20, 27), ARGB(50, 255, 255, 255), FALSE, 0);
    hotAdd(0, r);   /* 占位：避免穿透到下面卡片 —— 真实判定走 popupHit */

    for (size_t i = 0; i < g_popup.items.size(); i++) {
        RECT it = { r.left + PX(4), r.top + PX(4) + (int)i * itemH, r.right - PX(12), r.top + PX(4) + (int)(i + 1) * itemH };
        if ((int)i == g_popup.hover) rrFill(it, PX(7), g_th.hover, g_th.hover);
        RECT tt = it;
        tt.left += PX(9);
        if ((int)i == g_popup.sel) {
            txt(tt, g_popup.items[i].c_str(), ARGB(255, R_OF(g_accent), G_OF(g_accent), B_OF(g_accent)),
                fSmall, DT_LEFT | DT_VCENTER);
            RECT dot = { it.right - PX(16), (it.top + it.bottom) / 2 - PX(2), it.right - PX(12), (it.top + it.bottom) / 2 + PX(2) };
            circleFill((dot.left + dot.right) / 2, (dot.top + dot.bottom) / 2, PX(5), g_accent);
        } else {
            txt(tt, g_popup.items[i].c_str(), g_th.text, fSmall, DT_LEFT | DT_VCENTER);
        }
        /* 文本左侧内边距 */
    }
}

BOOL popupHit(int x, int y, int *outId, int *outIndex)
{
    RECT r = popupRect();
    *outId = ID_NONE;
    *outIndex = -1;
    if (x < r.left || x >= r.right || y < r.top || y >= r.bottom) return FALSE;
    int itemH = PX(30);
    int idx = (y - r.top - PX(4)) / itemH;
    if (idx >= 0 && idx < (int)g_popup.items.size()) *outIndex = idx;
    return TRUE;
}

// ------------------------------------------------------------------ 弹窗

RECT modalRect(void)
{
    int w = PX(600), h = PX(440);
    /* 高度自适应内容，短提示不撑成大空块 */
    int fit = PX(84) + (int)g_modal.lines.size() * PX(20) + PX(64) + PX(10);
    if (fit < h) h = fit;
    if (h < PX(196)) h = PX(196);
    int maxW = L.rc.right - PX(60), maxH = L.rc.bottom - PX(110);
    if (w > maxW) w = maxW;
    if (h > maxH) h = maxH;
    int cx = L.rc.right / 2, cy = L.rc.bottom / 2 + L.ch / 2;
    RECT r = { cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2 };
    return r;
}

static void drawModalIcon(int kind, int cx, int cy, int d)
{
    if (kind == 1) {
        circleFill(cx, cy, d, ARGB(28, 126, 224, 160));
        circleRing(cx, cy, d, PX(2), ARGB(220, 126, 224, 160));
        /* 对勾 */
        for (int i = 0; i < d / 6; i++) {
            rectFill(cx - d / 5 + i, cy, PX(2), PX(2), ARGB(255, 126, 224, 160));
            rectFill(cx - d / 5 + i, cy + i, PX(2), PX(2), ARGB(255, 126, 224, 160));
        }
        for (int i = 0; i < d / 5; i++)
            rectFill(cx - d / 14 + i, cy + d / 12 - i, PX(2), PX(2), ARGB(255, 126, 224, 160));
    } else if (kind == 2) {
        circleFill(cx, cy, d, ARGB(28, 255, 196, 107));
        circleRing(cx, cy, d, PX(2), ARGB(220, 255, 196, 107));
        rectFill(cx - PX(1), cy - PX(7), PX(3), PX(9), ARGB(255, 255, 196, 107));
        circleFill(cx, cy + PX(5), PX(4), ARGB(255, 255, 196, 107));
    } else if (kind == 3) {
        circleFill(cx, cy, d, ARGB(28, 255, 157, 157));
        circleRing(cx, cy, d, PX(2), ARGB(220, 255, 157, 157));
        int t = d / 6;
        for (int i = 0; i <= t; i++) {
            rectFill(cx - t + i, cy - t + i, PX(2), PX(2), ARGB(255, 255, 157, 157));
            rectFill(cx + t - i, cy - t + i, PX(2), PX(2), ARGB(255, 255, 157, 157));
            rectFill(cx - t + i, cy + t - i, PX(2), PX(2), ARGB(255, 255, 157, 157));
            rectFill(cx + t - i, cy + t - i, PX(2), PX(2), ARGB(255, 255, 157, 157));
        }
    }
}

void paintModal(void)
{
    float te = g_dlgT / 1000.0f;
    te = 1.0f - (1.0f - te) * (1.0f - te);
    int dy = (int)((1.0f - te) * PX(14));

    RECT d = modalRect();
    d.top += dy; d.bottom += dy;

    rectFill(0, 0, L.rc.right, L.rc.bottom, ARGB((int)(140 * te), 8, 9, 14));

    rrGlow(d, PX(16), PX(36), ARGB((int)(160 * te), 0, 0, 0), PX(14));
    glassPanel(d, PX(16), ARGB(250, 28, 31, 41), ARGB(248, 20, 22, 29), ARGB(60, 255, 255, 255), TRUE, 0);

    /* 头部 */
    int hp = PX(18);
    drawModalIcon(g_modal.icon, d.left + hp + PX(20), d.top + PX(20) + PX(20), PX(40));
    {
        RECT t = { d.left + hp + PX(48), d.top + PX(18), d.right - PX(50), d.top + PX(44) };
        txtClip(t, g_modal.title.c_str(), g_th.text, fBold, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
        RECT s = { t.left, d.top + PX(42), t.right, d.top + PX(64) };
        txtClip(s, g_modal.sub.c_str(), g_th.faint, fTiny, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }
    /* 右上关闭 */
    {
        RECT x = { d.right - PX(40), d.top + PX(14), d.right - PX(12), d.top + PX(42) };
        if (g_hover == ID_DLG_OK) rrFill(x, PX(6), g_th.hover, g_th.hover);
        int cx = (x.left + x.right) / 2, cy = (x.top + x.bottom) / 2, t = PX(4);
        for (int i = 0; i <= t; i++) {
            rectFill(cx - t + i, cy - t + i, PX(1) + 1, PX(1) + 1, g_th.sub);
            rectFill(cx + t - i, cy - t + i, PX(1) + 1, PX(1) + 1, g_th.sub);
            rectFill(cx - t + i, cy + t - i, PX(1) + 1, PX(1) + 1, g_th.sub);
            rectFill(cx + t - i, cy + t - i, PX(1) + 1, PX(1) + 1, g_th.sub);
        }
        hotAdd(ID_DLG_OK, x);
    }
    rectFill(d.left + PX(18), d.top + PX(74), d.right - d.left - PX(36), 1, ARGB(18, 255, 255, 255));

    /* 内容 */
    RECT body = { d.left + PX(20), d.top + PX(84), d.right - PX(20), d.bottom - PX(64) };
    int lineH = PX(20);
    HRGN rg = CreateRectRgn(body.left, body.top, body.right, body.bottom);
    SelectClipRgn(g_dc, rg);
    int n = (int)g_modal.lines.size();
    int vis = (body.bottom - body.top) / lineH;
    int first = g_modal.scroll;
    if (first > n - vis) first = std::max(0, n - vis);
    for (int i = first; i < n && i < first + vis; i++) {
        DWORD c = g_th.sub;
        switch (g_modal.lines[i].kind) {
        case LK_OK: c = ARGB(255, 126, 224, 160); break;
        case LK_WARN: c = ARGB(255, 255, 196, 107); break;
        case LK_FAIL: c = ARGB(255, 255, 157, 157); break;
        case LK_ACCENT: c = g_accent; break;
        case LK_DIM: c = g_th.faint; break;
        default: c = ARGB(235, 236, 240, 248); break;
        }
        RECT r = { body.left, body.top + (i - first) * lineH, body.right, body.top + (i - first + 1) * lineH };
        txtClip(r, g_modal.lines[i].text.c_str(), c, fSmall, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }
    SelectClipRgn(g_dc, NULL);
    DeleteObject(rg);
    if (n > vis) {
        RECT track = { body.right + PX(6), body.top, body.right + PX(9), body.bottom };
        drawScrollThumb(track, n * lineH, vis * lineH, g_modal.scroll * lineH);
    }

    /* 底部按钮 */
    {
        int bh = PX(34), bw = PX(116), noW = bw, yesW = bw;
        if (g_modal.twoButtons) {
            if (!g_modal.yesLabel.empty()) {
                int tw = textW(fBtn, g_modal.yesLabel.c_str()) + PX(30);
                if (tw > yesW) yesW = tw;      /* 文案较长（如「选择 cookies.txt…」）时按钮加宽 */
            }
            if (!g_modal.noLabel.empty()) {
                int tw = textW(fBtn, g_modal.noLabel.c_str()) + PX(30);
                if (tw > noW) noW = tw;
            }
        }
        RECT ok = { d.right - PX(20) - yesW, d.bottom - PX(20) - bh, d.right - PX(20), d.bottom - PX(20) };
        if (g_modal.twoButtons) {
            RECT no = { ok.left - PX(10) - noW, ok.top, ok.left - PX(10), ok.bottom };
            drawButton(ID_DLG_NO, no, g_modal.noLabel.empty() ? L"取消" : g_modal.noLabel.c_str(), BTN_GHOST, TRUE, 0);
            drawButton(ID_DLG_YES, ok, g_modal.yesLabel.empty() ? L"继续" : g_modal.yesLabel.c_str(), BTN_ACCENT, TRUE, 0);
        } else {
            drawButton(ID_DLG_OK, ok, L"关闭", BTN_ACCENT, TRUE, 0);
        }
    }
}

void modalOpen(int type)
{
    g_modal.type = type;
    g_modal.scroll = 0;
    g_dlgT = 0;
    g_dialogAnim = TRUE;
    /* 动画统一由 2 号定时器推进（空闲时它已自杀），这里重新拉起；twoButtons 由调用方自行设置 */
    SetTimer(g_hwnd, 2, 16, NULL);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

// ------------------------------------------------------------------ 输入反馈

void uiPressStart(int id, int x, int y)
{
    RECT pr;
    int oldPress = g_pressId;
    g_pressId = id;
    SetCapture(g_hwnd);
    g_rippleId = id;
    g_rippleX = x; g_rippleY = y;
    if (hotRect(id, &pr)) {
        int rw = pr.right - pr.left, rh = pr.bottom - pr.top;
        g_rippleMaxR = (int)(sqrt((float)rw * rw + (float)rh * rh) / 2) + PX(6);
    } else {
        g_rippleMaxR = PX(40);
    }
    g_rippleT = 0;
    SetTimer(g_hwnd, 2, 16, NULL);
    if (oldPress && hotRect(oldPress, &pr)) { pr = expandR(pr, PX(34)); InvalidateRect(g_hwnd, &pr, FALSE); }
    if (hotRect(id, &pr)) { pr = expandR(pr, PX(34)); InvalidateRect(g_hwnd, &pr, FALSE); }
}

void uiPressEnd(void)
{
    if (g_pressId) {
        RECT pr;
        int id = g_pressId;
        g_pressId = 0;
        if (hotRect(id, &pr)) { pr = expandR(pr, PX(34)); InvalidateRect(g_hwnd, &pr, FALSE); }
    }
    if (GetCapture() == g_hwnd) ReleaseCapture();
}

void uiTabFocus(void)
{
    int i, j, n = 0, cur = -1, next;
    static int order[MAXHOT];
    for (i = 0; i < g_hotN; i++)
        if (g_hot[i].id > 0) order[n++] = i;
    for (i = 0; i < n; i++) {
        int k = i;
        for (j = i + 1; j < n; j++) {
            RECT *a = &g_hot[order[j]].r, *b = &g_hot[order[k]].r;
            if (a->top < b->top || (a->top == b->top && a->left < b->left)) k = j;
        }
        if (k != i) { int t = order[i]; order[i] = order[k]; order[k] = t; }
    }
    for (i = 0; i < n; i++)
        if (g_hot[order[i]].id == g_focusId) { cur = i; break; }
    if (n == 0) return;
    next = (cur + 1) % n;
    {
        int old = g_focusId;
        g_focusId = g_hot[order[next]].id;
        hoverRepaint(g_hwnd, old, g_focusId);
    }
}

void uiShutdown(void)
{
    g_hotN = 0;
}
