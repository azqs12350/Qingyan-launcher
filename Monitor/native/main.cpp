// 监控器 · 桌面性能悬浮窗（原生 Win32 + GDI+，替代 Monitor.ps1 的 WinForms 实现）
// 界面与旧版逐像素对齐：296x216 展开 / 296x62 紧凑（按 DPI 缩放），右上角置顶，圆角 10。
#include "monitor.h"

#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <windowsx.h>

#include <gdiplus.h>

#include <cmath>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

using namespace Gdiplus;

namespace {

// 以下都是 100% DPI 下的逻辑尺寸，绘制时统一乘 gScale
const int kWidth = 296;
const int kFullHeight = 247;  // 6 行指标：CPU / 内存 / 磁盘 / 网络 / GPU / 功耗
const int kCompactHeight = 62;
const int kRadius = 10;

const Color kBg(255, 26, 29, 35);
const Color kText(255, 233, 236, 240);
const Color kDim(255, 148, 155, 166);
const Color kTrack(255, 48, 53, 62);
const Color kLine(255, 44, 49, 58);
const Color kOk(255, 120, 175, 120);
const Color kErr(255, 235, 110, 90);

const Color kCpuBar(255, 79, 195, 247);
const Color kMemBar(255, 102, 187, 106);
const Color kDiskBar(255, 255, 167, 38);
const Color kGpuBar(255, 239, 83, 80);

const double kMB = 1048576.0;
const double kGB = 1073741824.0;

const wchar_t* kWindowClass = L"QingYanMonitorOverlay";
const wchar_t* kRegPath = L"Software\\QingYan\\Monitor";
const UINT WM_APP_ACTIVATE = WM_APP + 1;
const int kHotkeyId = 1;

mon::Collector* gCollector = nullptr;
HWND gHwnd = nullptr;

FontFamily* gFamily = nullptr;
Font* gFontTitle = nullptr;
Font* gFontRow = nullptr;
Font* gFontSmall = nullptr;

double gScale = 1.0;
bool gCollapsed = false;
bool gDragging = false;
bool gDragArmed = false;
bool gHiddenByFullscreen = false;  // 前台全屏时自动让位
bool gUserHidden = false;          // Ctrl+Alt+M 手动隐藏
POINT gDragOrigin = {0, 0};
POINT gDragOffset = {0, 0};
std::wstring gLogDir;

int gTick = 0;
ULONGLONG gLastLogAt = 0;
bool gLogOk = true;
std::wstring gLogText = L"等待首次记录";

HDC gBackDC = nullptr;
HBITMAP gBackBmp = nullptr;
HGDIOBJ gBackOld = nullptr;
int gBackW = 0;
int gBackH = 0;

// 逻辑像素 → 物理像素
int S(int value) { return (int)(value * gScale + 0.5); }
REAL SR(double value) { return (REAL)(value * gScale); }

UINT systemDpi() {
  typedef UINT(WINAPI * GetDpiForSystemFn)(void);
  static GetDpiForSystemFn fn = nullptr;
  static bool resolved = false;
  if (!resolved) {
    resolved = true;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
      fn = reinterpret_cast<GetDpiForSystemFn>(reinterpret_cast<void*>(
          GetProcAddress(user32, "GetDpiForSystem")));
    }
  }
  if (fn) {
    UINT dpi = fn();
    if (dpi >= 48) return dpi;
  }
  HDC dc = GetDC(nullptr);  // Win7/旧系统兜底
  UINT dpi = 96;
  if (dc) {
    int logPixels = GetDeviceCaps(dc, LOGPIXELSX);
    if (logPixels >= 48) dpi = (UINT)logPixels;
    ReleaseDC(nullptr, dc);
  }
  return dpi;
}

std::wstring timeText() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t buf[16];
  swprintf(buf, 16, L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
  return std::wstring(buf);
}

bool lowerEquals(const std::wstring& text, const wchar_t* other) {
  std::wstring a = text, b(other);
  for (auto& ch : a) ch = (wchar_t)towlower(ch);
  for (auto& ch : b) ch = (wchar_t)towlower(ch);
  return a == b;
}

// 日志目录跟随程序位置：bin\Monitor.exe 时用 Monitor\logs，与旧版脚本目录下的 logs 一致
std::wstring resolveLogDir(const std::wstring& override) {
  if (!override.empty()) return override;
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring path(exe);
  size_t slash = path.find_last_of(L'\\');
  std::wstring dir = slash == std::wstring::npos ? path : path.substr(0, slash);
  slash = dir.find_last_of(L'\\');
  std::wstring leaf = slash == std::wstring::npos ? dir : dir.substr(slash + 1);
  if (lowerEquals(leaf, L"bin") && slash != std::wstring::npos) dir = dir.substr(0, slash);
  return dir + L"\\logs";
}

// 只保留 30 天内的 perf_*.txt —— 已移入 Collector（启动与跨天各跑一次），此处不再重复
bool regReadDword(const wchar_t* name, DWORD* value) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegPath, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
  DWORD type = 0;
  DWORD size = sizeof(DWORD);
  DWORD data = 0;
  bool ok = RegQueryValueExW(key, name, nullptr, &type, (LPBYTE)&data, &size) == ERROR_SUCCESS &&
            type == REG_DWORD;
  RegCloseKey(key);
  if (ok && value) *value = data;
  return ok;
}

void regWriteDword(const wchar_t* name, DWORD value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegPath, 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE*)&value, sizeof(DWORD));
  RegCloseKey(key);
}

// 记住位置与收起状态：下次启动回到原处，副屏拔掉时坐标失效则退回右上角
void saveSettings() {
  if (!gHwnd) return;
  RECT rc = {};
  if (GetWindowRect(gHwnd, &rc)) {
    regWriteDword(L"PosX", (DWORD)(rc.left & 0x7FFFFFFF));
    regWriteDword(L"PosY", (DWORD)(rc.top & 0x7FFFFFFF));
  }
  regWriteDword(L"Collapsed", gCollapsed ? 1u : 0u);
}

bool rectVisibleOnScreen(int x, int y, int w, int h) {
  RECT rc = {x, y, x + w, y + h};
  return MonitorFromRect(&rc, MONITOR_DEFAULTTONULL) != nullptr;
}

// 分辨率变化 / 拔副屏 / 工作区变动后，窗口可能落在看不见的地方：收回主屏右上角
void clampToVisibleArea() {
  if (!gHwnd) return;
  RECT rc = {};
  if (!GetWindowRect(gHwnd, &rc)) return;
  int w = rc.right - rc.left;
  int h = rc.bottom - rc.top;
  if (rectVisibleOnScreen(rc.left, rc.top, w, h)) return;

  RECT workArea = {};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  SetWindowPos(gHwnd, nullptr, workArea.right - w - S(12), workArea.top + S(12), 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  saveSettings();
}

// 启动前确认目录真的可写：整体拷到 Program Files 或只读盘时，日志和 error.log 会全灭
bool ensureWritableDir(const std::wstring& dir) {
  // CreateDirectoryW 不会建中间层，这里逐级创建
  for (size_t i = 3; i <= dir.size(); i++) {
    if (i == dir.size() || dir[i] == L'\\') {
      CreateDirectoryW(dir.substr(0, i).c_str(), nullptr);
    }
  }
  std::wstring probe = dir + L"\\.write-probe.tmp";
  HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_TEMPORARY, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  CloseHandle(file);
  DeleteFileW(probe.c_str());
  return true;
}

std::wstring localAppDataLogDir() {
  wchar_t base[MAX_PATH] = {};
  if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) return std::wstring();
  return std::wstring(base) + L"\\QingYan\\Monitor\\logs";
}

void createFonts() {
  gFamily = new FontFamily(L"Microsoft YaHei UI");
  if (!gFamily->IsAvailable()) {
    delete gFamily;
    gFamily = new FontFamily(L"Microsoft YaHei");
  }
  // 字号用 Point：GDI+ 会按绘制目标的 DPI 自动换算，DPI 变化只需重算坐标
  gFontTitle = new Font(gFamily, 9.5f, FontStyleBold, UnitPoint);
  gFontRow = new Font(gFamily, 9.0f, FontStyleRegular, UnitPoint);
  gFontSmall = new Font(gFamily, 8.0f, FontStyleRegular, UnitPoint);
}

void destroyFonts() {
  delete gFontTitle;
  delete gFontRow;
  delete gFontSmall;
  delete gFamily;
  gFontTitle = nullptr;
  gFontRow = nullptr;
  gFontSmall = nullptr;
  gFamily = nullptr;
}

void applyRegion(HWND hwnd, int width, int height) {
  HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, S(kRadius * 2), S(kRadius * 2));
  SetWindowRgn(hwnd, region, TRUE);
}

void releaseBackBuffer() {
  if (gBackDC) {
    if (gBackOld) SelectObject(gBackDC, gBackOld);
    DeleteDC(gBackDC);
    gBackDC = nullptr;
    gBackOld = nullptr;
  }
  if (gBackBmp) {
    DeleteObject(gBackBmp);
    gBackBmp = nullptr;
  }
  gBackW = 0;
  gBackH = 0;
}

void ensureBackBuffer(HDC hdc, int width, int height) {
  if (gBackDC && gBackW == width && gBackH == height) return;
  releaseBackBuffer();
  gBackDC = CreateCompatibleDC(hdc);
  gBackBmp = CreateCompatibleBitmap(hdc, width, height);
  gBackOld = SelectObject(gBackDC, gBackBmp);
  gBackW = width;
  gBackH = height;
}

void drawAll(Graphics& g, int w) {
  g.Clear(kBg);

  StringFormat alignNear;
  alignNear.SetAlignment(StringAlignmentNear);
  alignNear.SetLineAlignment(StringAlignmentCenter);
  alignNear.SetFormatFlags(StringFormatFlagsNoWrap);

  StringFormat alignFar;
  alignFar.SetAlignment(StringAlignmentFar);
  alignFar.SetLineAlignment(StringAlignmentCenter);
  alignFar.SetFormatFlags(StringFormatFlagsNoWrap);
  // 值列宽度固定，数值过长（大内存 / 多卡 / 三位数速率）时用省略号收尾而不是硬裁
  alignFar.SetTrimming(StringTrimmingEllipsisCharacter);

  StringFormat alignCenter;
  alignCenter.SetAlignment(StringAlignmentCenter);
  alignCenter.SetLineAlignment(StringAlignmentCenter);
  alignCenter.SetFormatFlags(StringFormatFlagsNoWrap);

  SolidBrush bText(kText);
  SolidBrush bDim(kDim);
  SolidBrush bTrack(kTrack);

  g.DrawString(L"性能监控", 4, gFontTitle, RectF(SR(6), SR(3), (REAL)w - SR(96), SR(22)),
               &alignNear, &bText);

  const wchar_t* toggleGlyph = gCollapsed ? L"+" : L"\u2212";
  g.DrawString(toggleGlyph, 1, gFontTitle, RectF((REAL)w - SR(74), SR(4), SR(36), SR(20)),
               &alignCenter, &bDim);
  g.DrawString(L"\u2715", 1, gFontTitle, RectF((REAL)w - SR(38), SR(4), SR(38), SR(20)),
               &alignCenter, &bDim);

  Pen pen(kLine, 1.0f);
  g.DrawLine(&pen, SR(6), SR(28), (REAL)w - SR(6), SR(28));

  const mon::Metrics& m = gCollector->metrics();

  // 紧凑态：只显示一行关键指标
  if (gCollapsed) {
    std::wstring cpu = m.hasCpu ? mon::formatNum(m.cpu, 0) + L"%" : L"—";
    std::wstring mem = m.hasMem ? mon::formatNum(m.memPct, 0) + L"%" : L"—";
    std::wstring disk = m.hasDisk ? mon::formatNum(m.diskPct, 0) + L"%" : L"—";
    std::wstring gpu = L"—";
    if (m.gpuState == mon::GpuOk && m.hasGpuUtil) {
      gpu = mon::formatNum(m.gpuUtil, 0) + L"%";
    } else if (m.gpuState != mon::GpuInit) {
      gpu = L"不可用";
    }
    std::wstring power = L"—";
    if (m.hasPower) {
      power = (m.powerMeasured ? L"" : L"≈") + mon::formatNum(m.powerTotalW, 0) + L"W";
    }
    std::wstring summary = L"CPU " + cpu + L" 内存 " + mem + L" 磁盘 " + disk + L" GPU " + gpu +
                           L" 功耗 " + power;
    RectF compactRect(SR(6), SR(31), (REAL)w - SR(12), SR(22));
    RectF measured;
    g.MeasureString(summary.c_str(), (INT)summary.size(), gFontRow, PointF(0, 0), &alignNear,
                    &measured);
    // 加了功耗后 9pt 常放不下（296 宽），放不下时整行退到 8pt，保证不裁字
    Font* compactFont = measured.Width > compactRect.Width ? gFontSmall : gFontRow;
    g.DrawString(summary.c_str(), (INT)summary.size(), compactFont, compactRect, &alignNear, &bText);
    return;
  }

  std::wstring cpuText = L"—";
  if (m.hasCpu) cpuText = mon::formatNum(m.cpu, 1) + L"%";

  std::wstring memText = L"—";
  if (m.hasMem) {
    memText = mon::formatNum(m.memUsedMB / 1024.0, 1) + L" / " +
              mon::formatNum(m.memTotalMB / 1024.0, 1) + L" GB   " +
              mon::formatNum(m.memPct, 0) + L"%";
  }

  std::wstring diskText = L"—";
  if (m.hasDisk) {
    diskText = mon::formatNum(m.diskPct, 0) + L"%   读 " + mon::formatNum(m.diskReadMB, 2) +
               L"   写 " + mon::formatNum(m.diskWriteMB, 2) + L" MB/s";
  }

  std::wstring netText = L"—";
  if (m.hasNet) {
    netText = L"↓ " + mon::formatRate(m.netDownBps) + L"   ↑ " + mon::formatRate(m.netUpBps);
  }

  std::wstring gpuText = m.gpuMsg;
  double gpuPct = -1.0;
  bool hasGpuPct = false;
  if (m.gpuState == mon::GpuOk) {
    gpuText = L"—";
    if (m.hasGpuUtil) {
      gpuText = mon::formatNum(m.gpuUtil, 0) + L"%";
      if (m.hasGpuMem) {
        if (m.gpuTotalBytes > 0) {
          gpuText += L"   显存 " + mon::formatNum(m.gpuMemUsedMB / 1024.0, 2) + L"/" +
                     mon::formatNum(m.gpuTotalBytes / kGB, 1) + L" GB";
        } else {
          gpuText += L"   显存 " + mon::formatNum(m.gpuMemUsedMB / 1024.0, 2) + L" GB";
        }
      }
      gpuPct = m.gpuUtil;
      hasGpuPct = true;
    }
  }

  // 功耗：估算值带 ≈，并附上 RAPL 实测的 CPU 封装功耗；电池实测（整机）时不带 ≈
  std::wstring powerText = L"—";
  if (m.hasPower) {
    powerText = std::wstring(m.powerMeasured ? L"" : L"≈ ") + mon::formatNum(m.powerTotalW, 0) + L" W";
    if (!m.powerMeasured && m.hasCpuPower) {
      powerText += L"   CPU " + mon::formatNum(m.cpuPowerW, 0) + L" W";
    }
  }

  struct Row {
    const wchar_t* label;
    const std::wstring* value;
    bool hasBar;
    double pct;
    Color bar;
  };

  Row rows[6] = {
      {L"CPU", &cpuText, m.hasCpu, m.cpu, kCpuBar},
      {L"内存", &memText, m.hasMem, m.memPct, kMemBar},
      {L"磁盘", &diskText, m.hasDisk, m.diskPct, kDiskBar},
      {L"网络", &netText, false, 0.0, Color(255, 0, 0, 0)},
      {L"GPU", &gpuText, hasGpuPct, gpuPct, kGpuBar},
      {L"功耗", &powerText, false, 0.0, Color(255, 0, 0, 0)},
  };

  REAL y = SR(33);
  for (const Row& row : rows) {
    g.DrawString(row.label, (INT)wcslen(row.label), gFontRow,
                 RectF(SR(6), y, SR(46), SR(18)), &alignNear, &bDim);
    g.DrawString(row.value->c_str(), (INT)row.value->size(), gFontRow,
                 RectF(SR(56), y, (REAL)w - SR(62), SR(18)), &alignFar, &bText);
    if (row.hasBar) {
      double pct = row.pct;
      if (pct < 0.0) pct = 0.0;
      if (pct > 100.0) pct = 100.0;
      g.FillRectangle(&bTrack, SR(6), y + SR(20), (REAL)w - SR(12), SR(3));
      REAL barWidth = (REAL)(((double)w - SR(12)) * pct / 100.0);
      if (barWidth >= SR(0.6)) {
        SolidBrush bar(row.bar);
        g.FillRectangle(&bar, SR(6), y + SR(20), barWidth, SR(3));
      }
    }
    y += SR(31);
  }

  SolidBrush bLog(gLogOk ? kOk : kErr);
  g.DrawString(gLogText.c_str(), (INT)gLogText.size(), gFontSmall,
               RectF(SR(6), SR(224), (REAL)w - SR(12), SR(16)), &alignNear, &bLog);
}

void paintWindow(HWND hwnd, HDC hdc) {
  RECT rc;
  GetClientRect(hwnd, &rc);
  int w = rc.right;
  int h = rc.bottom;
  if (w <= 0 || h <= 0) return;

  ensureBackBuffer(hdc, w, h);
  if (!gBackDC || !gBackBmp) return;

  {
    Graphics g(gBackDC);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    drawAll(g, w);
  }
  BitBlt(hdc, 0, 0, w, h, gBackDC, 0, 0, SRCCOPY);
}

void setCollapsed(bool state) {
  gCollapsed = state;
  int height = S(state ? kCompactHeight : kFullHeight);
  SetWindowPos(gHwnd, nullptr, 0, 0, S(kWidth), height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  applyRegion(gHwnd, S(kWidth), height);
  InvalidateRect(gHwnd, nullptr, TRUE);
}

// 前台是不是一个铺满显示器的窗口（全屏视频 / 游戏 / 演示）；桌面外壳与最小化窗口不算
bool foregroundFullscreen() {
  HWND fg = GetForegroundWindow();
  if (!fg || fg == gHwnd) return false;

  DWORD pid = 0;
  GetWindowThreadProcessId(fg, &pid);
  if (pid == GetCurrentProcessId()) return false;
  if (IsIconic(fg) || !IsWindowVisible(fg)) return false;

  wchar_t cls[64] = {};
  GetClassNameW(fg, cls, 64);
  if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
      wcscmp(cls, L"Shell_TrayWnd") == 0) {
    return false;  // 桌面本身也铺满，不能算全屏
  }

  RECT fr = {};
  if (!GetWindowRect(fg, &fr)) return false;
  HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi = {};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(mon, &mi)) return false;
  // 只有全屏窗口和悬浮窗在同一块屏上才让位，副屏播全屏不该影响主屏的浮窗
  if (gHwnd && MonitorFromWindow(gHwnd, MONITOR_DEFAULTTONEAREST) != mon) return false;
  return fr.left <= mi.rcMonitor.left && fr.top <= mi.rcMonitor.top &&
         fr.right >= mi.rcMonitor.right && fr.bottom >= mi.rcMonitor.bottom;
}

// 显示与否 = 用户没手动隐藏 且 前台不是全屏
void applyVisibility() {
  if (!gHwnd) return;
  bool want = !gUserHidden && !gHiddenByFullscreen;
  bool visible = IsWindowVisible(gHwnd) != FALSE;
  if (want && !visible) {
    ShowWindow(gHwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(gHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  } else if (!want && visible) {
    ShowWindow(gHwnd, SW_HIDE);
  }
}

void onTimer() {
  gTick++;

  // 前台进全屏就让位，退出全屏自动回来
  bool fullscreen = foregroundFullscreen();
  if (fullscreen != gHiddenByFullscreen) {
    gHiddenByFullscreen = fullscreen;
    applyVisibility();
  }
  // 磁盘与 GPU 走性能计数器：降到每 5 秒一次，且互相错开
  bool skipDisk = (gTick % 5) != 0;
  bool skipGpu = (gTick % 5) != 2;
  try {
    gCollector->sample(gTick, skipDisk, skipGpu);
  } catch (...) {
    gCollector->logError(L"sample", L"采样抛出异常，已跳过本拍");
  }

  ULONGLONG now = GetTickCount64();
  // 启动后前 6 秒不写日志：等 GPU 的 5 秒采样到齐，避免首行出现「ok 但全是空值」
  if (gLastLogAt == 0 && gTick < 6) {
    InvalidateRect(gHwnd, nullptr, FALSE);
    return;
  }
  if (gLastLogAt == 0 || now - gLastLogAt >= 10000) {
    std::wstring err;
    if (gCollector->writeRow(&err)) {
      // 按计划时间推进，避免每次写盘耗时累积成漂移
      gLastLogAt = gLastLogAt == 0 ? now : gLastLogAt + 10000;
      if (now - gLastLogAt > 10000) gLastLogAt = now;
      gLogOk = true;
      gLogText = L"日志已写入 " + timeText() + L" · 每 10 秒追加";
    } else {
      gLogOk = false;
      gLastLogAt = now;  // 失败按 10 秒退避，别每拍都去撞一次磁盘
      gCollector->logError(L"log", err);
      gLogText = L"日志写入失败（详见 logs\\error.log）";
    }
  }
  InvalidateRect(gHwnd, nullptr, FALSE);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      paintWindow(hwnd, hdc);
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;  // 背景由双缓冲整体绘制
    case WM_SIZE:
      releaseBackBuffer();
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_DPICHANGED: {
      // PerMonitorV2：换到不同缩放的显示器时重算尺寸；字号是 Point，会自动跟着 DPI 走
      gScale = (double)HIWORD(wp) / 96.0;
      if (gScale < 0.8) gScale = 0.8;
      if (gScale > 4.0) gScale = 4.0;
      releaseBackBuffer();
      RECT* suggested = (RECT*)lp;
      int w = S(kWidth);
      int h = S(gCollapsed ? kCompactHeight : kFullHeight);
      SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, w, h,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      applyRegion(hwnd, w, h);
      InvalidateRect(hwnd, nullptr, TRUE);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      RECT rc;
      GetClientRect(hwnd, &rc);
      int x = GET_X_LPARAM(lp);
      int y = GET_Y_LPARAM(lp);
      // 关闭按钮：右上角 38x30 区域
      if (x >= rc.right - S(38) && y <= S(30)) {
        DestroyWindow(hwnd);
        return 0;
      }
      // 展开/收起：关闭按钮左侧 36x30 区域（与拖动互斥）
      if (x >= rc.right - S(74) && y <= S(30)) {
        setCollapsed(!gCollapsed);
        saveSettings();
        return 0;
      }
      POINT cursor;
      GetCursorPos(&cursor);
      RECT window;
      GetWindowRect(hwnd, &window);
      gDragOffset.x = cursor.x - window.left;
      gDragOffset.y = cursor.y - window.top;
      gDragOrigin = cursor;
      gDragArmed = true;  // 位移超过系统拖动阈值才算拖动，点击不误触
      SetCapture(hwnd);
      return 0;
    }
    case WM_MOUSEMOVE:
      if (gDragArmed) {
        POINT cursor;
        GetCursorPos(&cursor);
        if (!gDragging) {
          int dx = cursor.x - gDragOrigin.x;
          int dy = cursor.y - gDragOrigin.y;
          int limit = GetSystemMetrics(SM_CXDRAG) / 2;
          if (dx > limit || dx < -limit || dy > limit || dy < -limit) gDragging = true;
        }
        if (gDragging) {
          SetWindowPos(hwnd, nullptr, cursor.x - gDragOffset.x, cursor.y - gDragOffset.y, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
      }
      return 0;
    case WM_LBUTTONUP:
      if (gDragArmed) {
        bool moved = gDragging;
        gDragging = false;
        gDragArmed = false;
        ReleaseCapture();
        if (moved) saveSettings();
      }
      return 0;
    case WM_CAPTURECHANGED:
      gDragging = false;
      gDragArmed = false;
      return 0;
    case WM_TIMER:
      if (wp == 1) {
        onTimer();
      } else if (wp == 2) {
        // 350ms 后补第二帧：窗口已经可见，预热不再阻塞启动
        KillTimer(hwnd, 2);
        try {
          gCollector->finishPriming();
        } catch (...) {
          gCollector->logError(L"prime", L"预热第二帧抛出异常");
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_DISPLAYCHANGE:
      // 改分辨率 / 拔副屏 / 缩放变了：确保窗口还在可见区域
      clampToVisibleArea();
      InvalidateRect(hwnd, nullptr, TRUE);
      return 0;
    case WM_SETTINGCHANGE:
      if (wp == SPI_SETWORKAREA) clampToVisibleArea();
      return 0;
    case WM_HOTKEY:
      if (wp == (WPARAM)kHotkeyId) {
        gUserHidden = !gUserHidden;
        applyVisibility();
      }
      return 0;
    case WM_POWERBROADCAST:
      if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND ||
          wp == PBT_APMRESUMECRITICAL) {
        // 睡眠回来：计数器与差值基线全部重建，并把节奏重新对齐
        try {
          gCollector->onResume();
        } catch (...) {
          gCollector->logError(L"resume", L"唤醒恢复抛出异常");
        }
        gTick = 0;
        gLastLogAt = GetTickCount64();
        InvalidateRect(hwnd, nullptr, TRUE);
      }
      return TRUE;
    case WM_APP_ACTIVATE:
      // 重复点启动器时把已有窗口召回：取消收起、取消手动隐藏、重新置顶
      gUserHidden = false;
      if (gCollapsed) {
        setCollapsed(false);
        saveSettings();
      }
      ShowWindow(hwnd, SW_SHOWNOACTIVATE);
      SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      InvalidateRect(hwnd, nullptr, TRUE);
      return 0;
    case WM_DESTROY:
      saveSettings();
      UnregisterHotKey(hwnd, kHotkeyId);
      KillTimer(hwnd, 1);
      KillTimer(hwnd, 2);
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// FindWindow 在某些桌面/权限组合下搜不到本窗口（实测返回 0，EnumWindows 却能找到），
// 所以自己枚举一遍按类名匹配，保证二次启动一定能召回旧窗口
// 未捕获异常/崩溃也要留下痕迹：窗口"莫名消失"时至少能从 error.log 查出原因
void appendCrashLog(const std::wstring& text) {
  CreateDirectoryW(gLogDir.c_str(), nullptr);
  std::wstring path = gLogDir + L"\\error.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t head[64];
  swprintf(head, 64, L"%04d-%02d-%02d %02d:%02d:%02d  ", st.wYear, st.wMonth, st.wDay, st.wHour,
           st.wMinute, st.wSecond);
  std::wstring line = std::wstring(head) + text + L"\r\n";
  int size = (int)line.size() * 2 + 2;
  std::string bytes((size_t)size, '\0');
  int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), bytes.data(), size,
                              nullptr, nullptr);
  DWORD written = 0;
  if (n > 0) WriteFile(file, bytes.data(), (DWORD)n, &written, nullptr);
  CloseHandle(file);
}

LONG WINAPI crashFilter(EXCEPTION_POINTERS* info) {
  DWORD code = 0;
  void* address = nullptr;
  if (info && info->ExceptionRecord) {
    code = info->ExceptionRecord->ExceptionCode;
    address = info->ExceptionRecord->ExceptionAddress;
  }

  wchar_t module[MAX_PATH] = L"未知";
  HMODULE handle = nullptr;
  if (address &&
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCWSTR)address, &handle) &&
      handle) {
    GetModuleFileNameW(handle, module, MAX_PATH);
    wchar_t* leaf = wcsrchr(module, L'\\');
    if (leaf) memmove(module, leaf + 1, (wcslen(leaf + 1) + 1) * sizeof(wchar_t));
  }

  wchar_t text[320];
  swprintf(text, 320, L"崩溃：异常码 0x%08lX，地址 %p，模块 %s", code, address, module);
  appendCrashLog(text);
  return EXCEPTION_EXECUTE_HANDLER;
}

BOOL CALLBACK findOverlayProc(HWND hwnd, LPARAM param) {
  wchar_t cls[64] = {};
  if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, kWindowClass) == 0) {
    *reinterpret_cast<HWND*>(param) = hwnd;
    return FALSE;
  }
  return TRUE;
}

HWND findExistingOverlay() {
  HWND found = nullptr;
  EnumWindows(findOverlayProc, (LPARAM)&found);
  return found;
}

std::wstring parseLogDirOverride() {
  std::wstring result;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv) return result;
  for (int i = 1; i < argc; i++) {
    if (wcscmp(argv[i], L"--log-dir") == 0 && i + 1 < argc) {
      result = argv[i + 1];
      break;
    }
  }
  LocalFree(argv);
  return result;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
  gLogDir = resolveLogDir(parseLogDirOverride());
  // 崩溃与未捕获异常都落盘：窗口"莫名消失"至少能查
  SetUnhandledExceptionFilter(crashFilter);
  std::set_terminate([] { appendCrashLog(L"std::terminate：未捕获的 C++ 异常，进程结束"); });

  // 已有实例：直接把旧窗口召回到最前，而不是静默退出让用户以为没启动
  SetLastError(0);
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\QingYan.Monitor.Overlay");
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(mutex);
    HWND existing = findExistingOverlay();
    if (existing) PostMessageW(existing, WM_APP_ACTIVATE, 0, 0);
    return 0;
  }

  // 目录不可写（整体拷到 Program Files、只读盘）时退到用户目录，别让日志全灭
  if (!ensureWritableDir(gLogDir)) {
    std::wstring fallback = localAppDataLogDir();
    if (!fallback.empty() && ensureWritableDir(fallback)) gLogDir = fallback;
  }

  CreateDirectoryW(gLogDir.c_str(), nullptr);  // 清理交给 Collector::begin()

  UINT dpi = systemDpi();
  gScale = (double)dpi / 96.0;
  if (gScale < 0.8) gScale = 0.8;
  if (gScale > 4.0) gScale = 4.0;

  GdiplusStartupInput startupInput;
  ULONG_PTR token = 0;
  if (GdiplusStartup(&token, &startupInput, nullptr) != Ok) {
    appendCrashLog(L"GDI+ 初始化失败");
    return 1;
  }

  gCollector = new mon::Collector(gLogDir);
  try {
    gCollector->begin();  // 不再 Sleep(300)：窗口先出来，第二帧交给定时器
  } catch (...) {
    appendCrashLog(L"采集器初始化异常");
  }

  createFonts();

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.lpszClassName = kWindowClass;
  RegisterClassExW(&wc);

  RECT workArea = {};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  int width = S(kWidth);
  int fullHeight = S(kFullHeight);
  int compactHeight = S(kCompactHeight);
  int x = workArea.right - width - S(12);
  int y = workArea.top + S(12);

  DWORD savedX = 0;
  DWORD savedY = 0;
  DWORD savedCollapsed = 0;
  if (regReadDword(L"PosX", &savedX) && regReadDword(L"PosY", &savedY)) {
    int px = (int)savedX;
    int py = (int)savedY;
    if (rectVisibleOnScreen(px, py, width, fullHeight)) {
      x = px;
      y = py;
    }
  }
  if (regReadDword(L"Collapsed", &savedCollapsed)) gCollapsed = savedCollapsed != 0;

  gHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                          L"性能监控", WS_POPUP, x, y, width,
                          gCollapsed ? compactHeight : fullHeight, nullptr, nullptr, instance,
                          nullptr);
  if (!gHwnd) {
    appendCrashLog(L"创建悬浮窗失败");
    destroyFonts();
    delete gCollector;
    GdiplusShutdown(token);
    return 1;
  }

  applyRegion(gHwnd, width, gCollapsed ? compactHeight : fullHeight);
  ShowWindow(gHwnd, SW_SHOWNOACTIVATE);
  UpdateWindow(gHwnd);

  // Ctrl+Alt+M 显隐；被别的程序占用时静默失败，不影响其它功能
  RegisterHotKey(gHwnd, kHotkeyId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, L'M');

  SetTimer(gHwnd, 1, 1000, nullptr);  // 常规采样
  SetTimer(gHwnd, 2, 350, nullptr);   // 预热第二帧（一次性）

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  releaseBackBuffer();
  destroyFonts();
  delete gCollector;
  GdiplusShutdown(token);
  if (mutex) CloseHandle(mutex);
  return 0;
}
