/* ============================================================================
 *  theme.cpp —— 8 套主题配色（沿用原 Cleaner 的调色板）、玻璃面板、配色过渡
 * ==========================================================================*/
#include "app.h"

Theme g_th, g_thFrom, g_thTo;
DWORD g_accent = OPQ(0xA8BAFF), g_accentFrom = OPQ(0xA8BAFF), g_accentTo = OPQ(0xA8BAFF);
int   g_themeT = 1000;
int   g_palIdx = 0;

struct Pal {
    DWORD bgA, bgB;
    DWORD g1, g2, g3;
    DWORD accent;
};

/* 取原 styles.css 的 --bg-1/--bg-2/--glow-1..3/--accent */
static const Pal PALS[8] = {
    /* 0 夜幕 midnight */
    { OPQ(0x1F212A), OPQ(0x0E0F14), AHEX(150, 0x7A94FF), AHEX(130, 0xFF96C6), AHEX(130, 0x5E7AFF), OPQ(0xA8BAFF) },
    /* 1 石墨 graphite */
    { OPQ(0x28292D), OPQ(0x101012), AHEX(120, 0xCDD2DC), AHEX(80,  0xFFFFFF), AHEX(120, 0xA0A6B2), OPQ(0xE2E6EE) },
    /* 2 深海 ocean */
    { OPQ(0x14262E), OPQ(0x080F14), AHEX(130, 0x54C6D6), AHEX(130, 0x4680FF), AHEX(120, 0x3AA0BE), OPQ(0x96E2EC) },
    /* 3 紫霭 lavender */
    { OPQ(0x2A243C), OPQ(0x110E18), AHEX(130, 0xAC98FF), AHEX(120, 0xFFAAE6), AHEX(130, 0x8C78FF), OPQ(0xD0C2FF) },
    /* 4 樱雾 sakura */
    { OPQ(0x2C1C26), OPQ(0x120C11), AHEX(140, 0xFF8CB4), AHEX(120, 0xA884FF), AHEX(130, 0xE26E96), OPQ(0xFFBED6) },
    /* 5 晨曦 dawn */
    { OPQ(0x362820), OPQ(0x150F0D), AHEX(140, 0xFFBC7A), AHEX(120, 0xFF8E98), AHEX(130, 0xFFAC6E), OPQ(0xFFD6AC) },
    /* 6 苔原 forest */
    { OPQ(0x18261F), OPQ(0x09100D), AHEX(140, 0x76D6A2), AHEX(120, 0x58BABE), AHEX(130, 0x5AC48C), OPQ(0xA8ECC6) },
    /* 7 霓虹 neon */
    { OPQ(0x121E2A), OPQ(0x080A12), AHEX(140, 0x5CF0DC), AHEX(120, 0xE25CFF), AHEX(130, 0x52B4FF), OPQ(0x96F0E6) },
};

static const wchar_t *PAL_NAMES[8] = {
    L"夜幕", L"石墨", L"深海", L"紫霭", L"樱雾", L"晨曦", L"苔原", L"霓虹"
};

int PaletteCount(void) { return 8; }
const wchar_t *PaletteName(int i) { return (i >= 0 && i < 8) ? PAL_NAMES[i] : L"夜幕"; }
void PaletteInit(void) { /* 静态表，无需额外初始化 */ }

void ComputeThemeTarget(void)
{
    const Pal *p = &PALS[(g_palIdx >= 0 && g_palIdx < 8) ? g_palIdx : 0];

    g_accentTo = p->accent;

    g_thTo.text  = ARGB(240, 255, 255, 255);
    g_thTo.sub   = ARGB(158, 255, 255, 255);
    g_thTo.sub2  = ARGB(112, 255, 255, 255);
    g_thTo.panelT = ARGB(28, 255, 255, 255);
    g_thTo.panelB = ARGB(11, 255, 255, 255);
    g_thTo.panelEdge = ARGB(58, 255, 255, 255);
    g_thTo.sideT  = ARGB(14, 255, 255, 255);
    g_thTo.sideB  = ARGB(5, 255, 255, 255);
    g_thTo.sideEdge = ARGB(26, 255, 255, 255);
    g_thTo.chromeT = ARGB(10, 255, 255, 255);
    g_thTo.chromeB = ARGB(4, 255, 255, 255);
    g_thTo.line   = ARGB(26, 255, 255, 255);
    g_thTo.field  = ARGB(38, 255, 255, 255);
    g_thTo.hover  = ARGB(42, 255, 255, 255);
    g_thTo.knob   = ARGB(242, 252, 253, 255);
    g_thTo.groove = ARGB(40, 255, 255, 255);
    g_thTo.bgA    = p->bgA;
    g_thTo.bgB    = p->bgB;

    g_thTo.blob[0] = p->g1;
    g_thTo.blob[1] = p->g2;
    g_thTo.blob[2] = p->g3;
    g_thTo.blob[3] = ARGB(A_OF(p->g1) * 3 / 4, R_OF(p->g3), G_OF(p->g2), B_OF(p->g1));

    /* 次级文字 alpha 压到面板叠背景的等效底色上 */
    g_thTo.sub  = FlattenOver(g_thTo.sub,  ARGB(255, 30, 31, 38));
    g_thTo.sub2 = FlattenOver(g_thTo.sub2, ARGB(255, 26, 27, 34));
}

/* 启动一次主题过渡（供 paint 插值用） */
void BeginThemeTransition(HWND hwnd)
{
    g_thFrom = g_th;
    g_accentFrom = g_accent;
    ComputeThemeTarget();
    g_themeT = 0;
    if (hwnd) SetTimer(hwnd, 7, 16, NULL);
}

void ApplyThemeNow(void)
{
    ComputeThemeTarget();
    g_th = g_thTo;
    g_accent = g_accentTo;
    g_themeT = 1000;
}

/* 玻璃面板：投影 + 半透明渐变 + 1px 高光边 + 顶部提亮 */
void GlassPanel(RECT r, int rad, DWORD topC, DWORD botC, DWORD edge, BOOL shadow, int glowR)
{
    if (shadow) {
        int gr = glowR > 0 ? glowR : PX(18);
        RRGlow(r, rad, gr, ARGB(80, 0, 0, 0), PX(4));
    }
    RRFill(r, rad, topC, botC);
    RRStroke(r, rad, 1, edge);
    {
        RECT t = r;
        t.bottom = r.top + PX(2);
        RRStroke(t, rad, 1, ARGB(38, 255, 255, 255));
    }
}
