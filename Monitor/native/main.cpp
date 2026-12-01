// 监控器 · 桌面性能悬浮窗（原生 Win32 + GDI+，替代 Monitor.ps1 的 WinForms 实现）
// 界面与旧版逐像素对齐：296x216 展开 / 296x62 紧凑，右上角置顶，圆角 10。
#include "monitor.h"

#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <windowsx.h>

#include <gdiplus.h>

#include <cmath>
#include <string>

using namespace Gdiplus;

namespace {

const int kWidth = 296;
const int kFullHeight = 216;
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

mon::Collector* gCollector = nullptr;
HWND gHwnd = nullptr;

FontFamily* gFamily = nullptr;
Font* gFontTitle = nullptr;
Font* gFontRow = nullptr;
Font* gFontSmall = nullptr;

bool gCollapsed = false;
bool gDragging = false;
ULONGLONG gResumeAt = 0;
POINT gDragOffset = {0, 0};

int gTick = 0;
ULONGLONG gLastLogAt = 0;
bool gLogOk = true;
std::wstring gLogText = L"等待首次记录";

HDC gBackDC = nullptr;
HBITMAP gBackBmp = nullptr;
HGDIOBJ gBackOld = nullptr;
int gBackW = 0;
int gBackH = 0;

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

void createFonts() {
  gFamily = new FontFamily(L"Microsoft YaHei UI");
  if (!gFamily->IsAvailable()) {
    delete gFamily;
    gFamily = new FontFamily(L"Microsoft YaHei");
  }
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
  HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, kRadius * 2, kRadius * 2);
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

  StringFormat alignFar;
  alignFar.SetAlignment(StringAlignmentFar);
  alignFar.SetLineAlignment(StringAlignmentCenter);

  StringFormat alignCenter;
  alignCenter.SetAlignment(StringAlignmentCenter);
  alignCenter.SetLineAlignment(StringAlignmentCenter);

  SolidBrush bText(kText);
  SolidBrush bDim(kDim);
  SolidBrush bTrack(kTrack);

  g.DrawString(L"性能监控", 4, gFontTitle, RectF(6, 3, (REAL)w - 96, 22), &alignNear, &bText);

  const wchar_t* toggleGlyph = gCollapsed ? L"+" : L"\u2212";
  g.DrawString(toggleGlyph, 1, gFontTitle, RectF((REAL)w - 74, 4, 36, 20), &alignCenter, &bDim);
  g.DrawString(L"\u2715", 1, gFontTitle, RectF((REAL)w - 38, 4, 38, 20), &alignCenter, &bDim);

  Pen pen(kLine, 1.0f);
  g.DrawLine(&pen, 6.0f, 28.0f, (REAL)w - 6.0f, 28.0f);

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
    std::wstring summary = L"CPU " + cpu + L"  内存 " + mem + L"  磁盘 " + disk + L"  GPU " + gpu;
    g.DrawString(summary.c_str(), (INT)summary.size(), gFontRow, RectF(6, 31, (REAL)w - 12, 22),
                 &alignNear, &bText);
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

  struct Row {
    const wchar_t* label;
    const std::wstring* value;
    bool hasBar;
    double pct;
    Color bar;
  };

  Row rows[5] = {
      {L"CPU", &cpuText, m.hasCpu, m.cpu, kCpuBar},
      {L"内存", &memText, m.hasMem, m.memPct, kMemBar},
      {L"磁盘", &diskText, m.hasDisk, m.diskPct, kDiskBar},
      {L"网络", &netText, false, 0.0, Color(255, 0, 0, 0)},
      {L"GPU", &gpuText, hasGpuPct, gpuPct, kGpuBar},
  };

  REAL y = 33.0f;
  for (const Row& row : rows) {
    g.DrawString(row.label, (INT)wcslen(row.label), gFontRow, RectF(6, y, 46, 18), &alignNear,
                 &bDim);
    g.DrawString(row.value->c_str(), (INT)row.value->size(), gFontRow,
                 RectF(56, y, (REAL)w - 62, 18), &alignFar, &bText);
    if (row.hasBar) {
      double pct = row.pct;
      if (pct < 0.0) pct = 0.0;
      if (pct > 100.0) pct = 100.0;
      g.FillRectangle(&bTrack, 6.0f, y + 20.0f, (REAL)w - 12.0f, 3.0f);
      REAL barWidth = (REAL)((w - 12) * pct / 100.0);
      if (barWidth >= 0.6f) {
        SolidBrush bar(row.bar);
        g.FillRectangle(&bar, 6.0f, y + 20.0f, barWidth, 3.0f);
      }
    }
    y += 31.0f;
  }

  SolidBrush bLog(gLogOk ? kOk : kErr);
  g.DrawString(gLogText.c_str(), (INT)gLogText.size(), gFontSmall, RectF(6, 193, (REAL)w - 12, 16),
               &alignNear, &bLog);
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
  int height = state ? kCompactHeight : kFullHeight;
  SetWindowPos(gHwnd, nullptr, 0, 0, kWidth, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  applyRegion(gHwnd, kWidth, height);
  InvalidateRect(gHwnd, nullptr, TRUE);
}

void onTimer() {
  ULONGLONG now = GetTickCount64();
  // 拖动窗口（以及松手后 300ms）不采集，避免拖动卡顿
  if (gDragging || now < gResumeAt) return;

  gTick++;
  // 磁盘与 GPU 走性能计数器：降到每 5 秒一次，且互相错开
  bool skipDisk = (gTick % 5) != 0;
  bool skipGpu = (gTick % 5) != 2;
  try {
    gCollector->sample(gTick, skipDisk, skipGpu);
  } catch (...) {
  }

  if (gLastLogAt == 0 || now - gLastLogAt >= 10000) {
    std::wstring err;
    if (gCollector->writeRow(&err)) {
      gLastLogAt = now;
      gLogOk = true;
      gLogText = L"日志已写入 " + timeText() + L" · 每 10 秒追加";
    } else {
      gLogOk = false;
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
    case WM_LBUTTONDOWN: {
      RECT rc;
      GetClientRect(hwnd, &rc);
      int x = GET_X_LPARAM(lp);
      int y = GET_Y_LPARAM(lp);
      // 关闭按钮：右上角 38x30 区域
      if (x >= rc.right - 38 && y <= 30) {
        DestroyWindow(hwnd);
        return 0;
      }
      // 展开/收起：关闭按钮左侧 36x30 区域（与拖动互斥）
      if (x >= rc.right - 74 && y <= 30) {
        setCollapsed(!gCollapsed);
        return 0;
      }
      POINT cursor;
      GetCursorPos(&cursor);
      RECT window;
      GetWindowRect(hwnd, &window);
      gDragOffset.x = cursor.x - window.left;
      gDragOffset.y = cursor.y - window.top;
      gDragging = true;
      gResumeAt = (ULONGLONG)-1;  // 拖动期间暂停采集
      SetCapture(hwnd);
      return 0;
    }
    case WM_MOUSEMOVE:
      if (gDragging) {
        POINT cursor;
        GetCursorPos(&cursor);
        SetWindowPos(hwnd, nullptr, cursor.x - gDragOffset.x, cursor.y - gDragOffset.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    case WM_LBUTTONUP:
      if (gDragging) {
        gDragging = false;
        gResumeAt = GetTickCount64() + 300;  // 松手后再缓 300ms 恢复采集
        ReleaseCapture();
      }
      return 0;
    case WM_CAPTURECHANGED:
      if (gDragging) {
        gDragging = false;
        gResumeAt = GetTickCount64() + 300;
      }
      return 0;
    case WM_TIMER:
      if (wp == 1) onTimer();
      return 0;
    case WM_DESTROY:
      KillTimer(hwnd, 1);
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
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
  SetLastError(0);
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\QingYan.Monitor.Overlay");
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    // 重复点击启动器时不再叠加第二个悬浮窗
    CloseHandle(mutex);
    return 0;
  }

  // 未捕获异常写 error.log，便于排查
  auto crashLog = [](const std::wstring& text) {
    std::wstring dir = resolveLogDir(L"");
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring path = dir + L"\\error.log";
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
  };

  std::wstring logDir = resolveLogDir(parseLogDirOverride());
  CreateDirectoryW(logDir.c_str(), nullptr);

  GdiplusStartupInput startupInput;
  ULONG_PTR token = 0;
  if (GdiplusStartup(&token, &startupInput, nullptr) != Ok) {
    crashLog(L"GDI+ 初始化失败");
    return 1;
  }

  gCollector = new mon::Collector(logDir);
  try {
    gCollector->initialize();
  } catch (...) {
    crashLog(L"采集器初始化异常");
  }

  createFonts();

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.lpszClassName = L"QingYanMonitorOverlay";
  RegisterClassExW(&wc);

  RECT workArea = {};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  int x = workArea.right - kWidth - 12;
  int y = workArea.top + 12;

  gHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                          L"性能监控", WS_POPUP, x, y, kWidth, kFullHeight, nullptr, nullptr,
                          instance, nullptr);
  if (!gHwnd) {
    crashLog(L"创建悬浮窗失败");
    destroyFonts();
    delete gCollector;
    GdiplusShutdown(token);
    return 1;
  }

  applyRegion(gHwnd, kWidth, kFullHeight);
  ShowWindow(gHwnd, SW_SHOWNOACTIVATE);
  UpdateWindow(gHwnd);
  SetTimer(gHwnd, 1, 1000, nullptr);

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
