// 内存清理原生版宿主：Win32 无边框窗口 + 系统材质 + 托盘常驻 + 定时清理，
// 界面仍是 HTML/CSS/JS（与 PyQt 版外观对齐），通过 WebView2 渲染。
//
// 参数（与 Python 版入口保持一致）：
//   (无参数) / --ui     打开完整界面（已在运行时只唤起已有窗口）
//   --clean             静默清理一次，不创建任何窗口
//   --report <文件>      配合 --clean，把本次结果额外写一份 JSON 给调用方
//   --depth <light|deep> 配合 --clean，指定力度；缺省跟随界面里保存的设置
#include <windows.h>
#include <windowsx.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

// 未公开接口与 COM 引用计数实现的兼容性告警
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"

#include "memclean.h"
#include "util.h"
#include "webview_host.h"

namespace {

const UINT WM_APP_SHOW = WM_APP + 1;
const UINT WM_APP_TRAY = WM_APP + 2;
const UINT WM_APP_REPLY = WM_APP + 3;
const UINT WM_APP_STEP = WM_APP + 4;
const UINT WM_APP_CLEAN_DONE = WM_APP + 5;
const UINT WM_APP_RESULT_FILE = WM_APP + 6;
const UINT WM_APP_ATTACH_CHILD = WM_APP + 7;

const UINT TRAY_UID = 1;
const UINT ID_TRAY_SHOW = 1;
const UINT ID_TRAY_CLEAN = 2;
const UINT ID_TRAY_DEPTH = 3;
const UINT ID_TRAY_PAUSE = 4;
const UINT ID_TRAY_QUIT = 5;

const UINT TIMER_SCHEDULE = 1;
const UINT TIMER_WATCH = 2;
const UINT TIMER_LINGER = 3;

const int kMinWidth = 540;
const int kMinHeight = 750;
const int kDefaultWidth = 580;
const int kDefaultHeight = 812;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HWND g_webviewChild = nullptr;
HANDLE g_singleMutex = nullptr;
bool g_trayAdded = false;
bool g_trayHintShown = false;
bool g_quitting = false;
bool g_quitPending = false;
bool g_accentApplied = false;
bool g_closeToTray = true;

mc::Json g_config = mc::Json::object();
mc::Json g_lastResult;
std::string g_displayedAt;
std::string g_cleanMode = "manual";
std::string g_cleanDepth = "light";
bool g_cleaning = false;

std::atomic<bool> g_stopping{false};

std::unique_ptr<mc::WebViewHost> g_view;

/* ------------------------------------------------------------- 系统材质 */

struct AccentPolicyLocal {
  int state;
  int flags;
  int gradientColor;
  int animationId;
};

struct CompositionAttribDataLocal {
  int attribute;
  void* data;
  SIZE_T size;
};

int systemBuild() {
  typedef LONG(WINAPI * RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
  static int cached = -1;
  if (cached >= 0) return cached;
  cached = 0;
  auto fn = reinterpret_cast<RtlGetVersionFn>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  if (!fn) return cached;
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  if (fn(&info) == 0) cached = static_cast<int>(info.dwBuildNumber);
  return cached;
}

void applyBackdrop(HWND window) {
  int corner = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(window, 33, &corner, sizeof(corner));

  // 34 = DWMWA_BORDER_COLOR，关掉 Win11 给带背板窗口自动描的 1px 浅色边框
  DWORD borderNone = 0xFFFFFFFEu;
  DwmSetWindowAttribute(window, 34, &borderNone, sizeof(borderNone));

  BOOL dark = TRUE;
  DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));

  HRESULT result = E_FAIL;
  if (systemBuild() >= 22000) {
    int backdrop = 2;  // DWMSBT_MAINWINDOW（云母）
    result = DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop));
  }

  // Win10 / 老版本 Win11 回退到未公开的亚克力接口
  typedef BOOL(WINAPI * SetCompositionFn)(HWND, CompositionAttribDataLocal*);
  auto setComposition = reinterpret_cast<SetCompositionFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
  bool accent = false;
  if (setComposition && FAILED(result)) {
    AccentPolicyLocal policy{};
    policy.state = 4;                   // ACCENT_ENABLE_ACRYLICBLURBEHIND
    policy.flags = 2;
    policy.gradientColor = 0xB01C1614;  // ABGR，略偏冷
    CompositionAttribDataLocal data{};
    data.attribute = 19;                // WCA_ACCENT_POLICY
    data.data = &policy;
    data.size = sizeof(policy);
    accent = setComposition(window, &data) != FALSE;
  }
  g_accentApplied = SUCCEEDED(result) || accent;

  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "backdrop hr=0x%08lX acrylic=%d",
                static_cast<unsigned long>(result), accent ? 1 : 0);
  qy::appendLog(mc::gPaths.logsDir, "window", buffer);
}

/* ---------------------------------------------------------------- 托盘 */

HICON trayIconHandle() {
  HICON icon = static_cast<HICON>(LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)));
  if (icon) return icon;
  return LoadIconW(nullptr, IDI_APPLICATION);
}

std::wstring modeText() { return g_config.strAt("depth") == "deep" ? L"深度模式" : L"轻度模式"; }

std::wstring trayTooltip() {
  std::wstring text = L"内存清理 · " + modeText();
  if (g_lastResult.isObject()) {
    double delta = g_lastResult.numAt("delta", 0);
    text += delta > 0 ? L" · 上次释放 " + qy::toWide(mc::formatBytes(delta)) : L" · 上次无明显变化";
  }
  if (g_config.boolAt("enabled", false) && g_config.numAt("intervalMinutes", 0) > 0) {
    text += L" · 每 " + qy::toWide(mc::formatMinutes(
                             static_cast<int>(g_config.numAt("intervalMinutes", 0))));
  }
  return text;
}

void refreshTrayTip() {
  if (!g_trayAdded) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  data.uFlags = NIF_TIP;
  wcsncpy_s(data.szTip, trayTooltip().c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

void addTrayIcon() {
  if (g_trayAdded || !g_window) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  data.uCallbackMessage = WM_APP_TRAY;
  data.hIcon = trayIconHandle();
  wcsncpy_s(data.szTip, trayTooltip().c_str(), _TRUNCATE);
  g_trayAdded = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
}

void removeTrayIcon() {
  if (!g_trayAdded) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  Shell_NotifyIconW(NIM_DELETE, &data);
  g_trayAdded = false;
}

void trayBalloon(const std::wstring& title, const std::wstring& text, UINT timeoutMs = 4000) {
  if (!g_trayAdded) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  data.uFlags = NIF_INFO;
  data.dwInfoFlags = NIIF_INFO;
  data.uTimeout = timeoutMs;
  wcsncpy_s(data.szInfoTitle, title.c_str(), _TRUNCATE);
  wcsncpy_s(data.szInfo, text.c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

/* -------------------------------------------------------------- 窗口行为 */

void showMainWindow() {
  if (!g_window) return;
  bool wasHidden = !IsWindowVisible(g_window);
  if (IsIconic(g_window)) ShowWindow(g_window, SW_RESTORE);
  ShowWindow(g_window, SW_SHOWNORMAL);
  SetForegroundWindow(g_window);
  if (g_view) g_view->focusWebView();

  // 材质窗口隐藏再显示时 DWM 需要一次重绘才会重新合成
  if (wasHidden) {
    SetWindowPos(g_window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    RedrawWindow(g_window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    DwmFlush();
  }
}

void hideToTray() {
  if (!g_window) return;
  ShowWindow(g_window, SW_HIDE);
  if (!g_trayHintShown) {
    trayBalloon(L"内存清理", L"已最小化到托盘，定时清理继续在后台运行", 3000);
    g_trayHintShown = true;
  }
}

void beginQuit() {
  if (g_quitting) return;
  if (g_cleaning) {
    // 清理动作不可中断，等这一轮结束后再退出
    g_quitPending = true;
    trayBalloon(L"内存清理", L"正在清理，结束后自动退出", 2000);
    return;
  }
  g_quitPending = false;
  g_quitting = true;
  removeTrayIcon();
  KillTimer(g_window, TIMER_SCHEDULE);
  KillTimer(g_window, TIMER_WATCH);
  DestroyWindow(g_window);
}

/* --------------------------------------------------------------- 定时清理 */

void applySchedule(bool restart) {
  if (!g_window) return;
  int minutes = static_cast<int>(g_config.numAt("intervalMinutes", 0));
  bool enabled = g_config.boolAt("enabled", false) && minutes > 0;
  if (enabled) {
    if (restart) {
      KillTimer(g_window, TIMER_SCHEDULE);
      SetTimer(g_window, TIMER_SCHEDULE, static_cast<UINT>(minutes) * 60u * 1000u, nullptr);
    }
  } else {
    KillTimer(g_window, TIMER_SCHEDULE);
  }
}

/* -------------------------------------------------------------- 清理流程 */

struct StepMessage {
  int index = 0;
  int kind = 0;  // 0 = 开始，1 = 结束
  std::string status;
  std::string message;
};

void startClean(const std::string& mode, const std::string& depth) {
  if (g_cleaning) return;
  g_cleaning = true;
  g_cleanMode = mode;
  g_cleanDepth = depth == "deep" ? "deep" : "light";

  // 托盘 / 定时触发的清理也要让界面进入「正在清理」状态
  if (g_view) {
    mc::Json payload = mc::Json::object();
    payload.set("mode", mode);
    payload.set("depth", g_cleanDepth);
    g_view->postEvent("clean:started", payload);
  }

  HWND window = g_window;
  std::string useDepth = g_cleanDepth;
  std::string useMode = mode;
  std::thread([window, useDepth, useMode]() {
    mc::CleanCallbacks callbacks;
    callbacks.onStepStart = [window](int index) {
      if (g_stopping.load()) return;
      auto* message = new StepMessage{index, 0, "", ""};
      if (!PostMessageW(window, WM_APP_STEP, 0, reinterpret_cast<LPARAM>(message))) {
        delete message;
      }
    };
    callbacks.onStepResult = [window](int index, const std::string& status,
                                      const std::string& text) {
      if (g_stopping.load()) return;
      auto* message = new StepMessage{index, 1, status, text};
      if (!PostMessageW(window, WM_APP_STEP, 0, reinterpret_cast<LPARAM>(message))) {
        delete message;
      }
    };

    mc::Json result = mc::runCleanup(useDepth, callbacks);
    mc::Json saved = mc::saveResult(result, useMode);
    if (g_stopping.load()) return;
    auto* payload = new mc::Json(saved);
    if (!PostMessageW(window, WM_APP_CLEAN_DONE, 0, reinterpret_cast<LPARAM>(payload))) {
      delete payload;
    }
  }).detach();
}

/* --------------------------------------------------------------- 请求分发 */

void postResult(long long id, const mc::Json& result) {
  if (g_view) g_view->postReply(id, result);
}

mc::Json memoryJson() {
  mc::MemoryStatus status{};
  mc::Json memory = mc::Json::object();
  if (!mc::memoryStatus(&status)) {
    memory.set("ok", false);
    return memory;
  }
  memory.set("ok", true);
  memory.set("total", status.total);
  memory.set("available", status.available);
  memory.set("load", status.load);
  return memory;
}

mc::Json stepsJson() {
  mc::Json list = mc::Json::array();
  for (const auto& step : mc::steps()) {
    mc::Json item = mc::Json::object();
    item.set("key", step.key);
    item.set("title", step.title);
    item.set("hint", step.hint);
    item.set("requiresAdmin", step.requiresAdmin);
    item.set("deepOnly", step.deepOnly);
    list.push(item);
  }
  return list;
}

void handleRequest(long long id, const std::string& method, const mc::Json& args) {
  if (method == "app:initial") {
    mc::Json result = mc::Json::object();
    result.set("config", g_config);
    result.set("memory", memoryJson());
    result.set("admin", mc::isAdmin());
    result.set("steps", stepsJson());
    result.set("lastResult", g_lastResult);
    result.set("trayAvailable", g_trayAdded);
    result.set("build", static_cast<double>(systemBuild()));
    postResult(id, result);
    return;
  }
  if (method == "mem:status") {
    postResult(id, memoryJson());
    return;
  }
  if (method == "mem:clean") {
    mc::Json result = mc::Json::object();
    if (g_cleaning) {
      result.set("started", false);
      result.set("reason", "busy");
      postResult(id, result);
      return;
    }
    std::string depth = args.strAt("depth");
    if (depth != "light" && depth != "deep") depth = g_config.strAt("depth", "light");
    startClean(args.strAt("mode", "manual"), depth);
    result.set("started", true);
    result.set("depth", depth);
    postResult(id, result);
    return;
  }
  if (method == "config:save") {
    g_config = mc::saveConfig(args);
    applySchedule(true);
    refreshTrayTip();
    // 托盘菜单的勾选状态跟着界面走
    if (g_view) {
      mc::Json payload = mc::Json::object();
      payload.set("config", g_config);
      g_view->postEvent("config:changed", payload);
    }
    postResult(id, g_config);
    return;
  }
  if (method == "config:get") {
    postResult(id, g_config);
    return;
  }
  if (method == "result:last") {
    postResult(id, mc::loadLastResult());
    return;
  }
  if (method == "win:minimize") {
    ShowWindow(g_window, SW_MINIMIZE);
    postResult(id, mc::Json(true));
    return;
  }
  if (method == "win:close" || method == "win:hide") {
    postResult(id, mc::Json(true));
    hideToTray();
    return;
  }
  if (method == "win:drag") {
    postResult(id, mc::Json(true));
    ReleaseCapture();
    SendMessageW(g_window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return;
  }
  if (method == "win:capabilities") {
    mc::Json result = mc::Json::object();
    result.set("platform", "win32");
    result.set("build", static_cast<double>(systemBuild()));
    result.set("tray", g_trayAdded);
    postResult(id, result);
    return;
  }
  if (method == "app:quit") {
    postResult(id, mc::Json(true));
    beginQuit();
    return;
  }
  if (method == "admin:relaunch") {
    mc::Json result = mc::Json::object();
    std::wstring exe = qy::joinPath(qy::exeDir(), L"MemClean.exe");
    if (!qy::fileExists(exe)) {
      result.set("ok", false);
      result.set("message", "找不到 MemClean.exe");
      postResult(id, result);
      return;
    }
    // 先落盘配置，避免新实例读到旧设置
    mc::saveConfig(g_config);
    HINSTANCE launched = ShellExecuteW(nullptr, L"runas", exe.c_str(), nullptr,
                                       mc::gPaths.appDir.c_str(), SW_SHOWNORMAL);
    bool ok = reinterpret_cast<INT_PTR>(launched) > 32;
    result.set("ok", ok);
    if (!ok) result.set("message", "没有获得管理员权限，系统级清理项仍会被跳过");
    postResult(id, result);
    if (ok) {
      // 先放掉单实例互斥量，否则提权后的新进程会以为「已在运行」而直接退出
      if (g_singleMutex) {
        CloseHandle(g_singleMutex);
        g_singleMutex = nullptr;
      }
      g_quitting = true;
      removeTrayIcon();
      DestroyWindow(g_window);
    }
    return;
  }

  mc::Json result = mc::Json::object();
  result.set("ok", false);
  result.set("message", "未知指令：" + method);
  postResult(id, result);
}

/* ---------------------------------------------------------------- 菜单 */

void showTrayMenu() {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"打开界面");
  AppendMenuW(menu, MF_STRING, ID_TRAY_CLEAN,
              g_config.strAt("depth") == "deep" ? L"立即清理（深度）" : L"立即清理（轻度）");
  AppendMenuW(menu, MF_STRING | (g_config.strAt("depth") == "deep" ? MF_CHECKED : MF_UNCHECKED),
              ID_TRAY_DEPTH, L"深度清理模式（可能短暂变慢）");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  bool enabled = g_config.boolAt("enabled", false);
  bool canResume = g_config.numAt("intervalMinutes", 0) > 0;
  AppendMenuW(menu,
              MF_STRING | (enabled || canResume ? 0 : MF_GRAYED),
              ID_TRAY_PAUSE, enabled ? L"暂停定时清理" : L"继续定时清理");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"退出");

  POINT cursor{};
  GetCursorPos(&cursor);
  SetForegroundWindow(g_window);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, cursor.x, cursor.y, 0,
                 g_window, nullptr);
  DestroyMenu(menu);
}

void toggleSchedule() {
  mc::Json patch = mc::Json::object();
  if (g_config.boolAt("enabled", false)) {
    patch.set("enabled", false);
    patch.set("paused", true);
  } else {
    int minutes = static_cast<int>(g_config.numAt("intervalMinutes", 0));
    if (minutes <= 0) minutes = mc::kDefaultInterval;
    patch.set("enabled", true);
    patch.set("paused", false);
    patch.set("intervalMinutes", minutes);
  }
  g_config = mc::saveConfig(patch);
  applySchedule(true);
  refreshTrayTip();
  if (g_view) {
    mc::Json payload = mc::Json::object();
    payload.set("config", g_config);
    g_view->postEvent("config:changed", payload);
  }
}

void toggleDepth() {
  mc::Json patch = mc::Json::object();
  patch.set("depth", g_config.strAt("depth") == "deep" ? "light" : "deep");
  g_config = mc::saveConfig(patch);
  refreshTrayTip();
  if (g_view) {
    mc::Json payload = mc::Json::object();
    payload.set("config", g_config);
    g_view->postEvent("config:changed", payload);
  }
}

/* ---------------------------------------------------------------- 窗口过程 */

LRESULT CALLBACK webViewChildProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR, DWORD_PTR) {
  if (message == WM_NCHITTEST && g_window) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    RECT frame{};
    GetWindowRect(g_window, &frame);
    const int border = 6;
    bool left = point.x >= frame.left && point.x < frame.left + border;
    bool right = point.x < frame.right && point.x >= frame.right - border;
    bool top = point.y >= frame.top && point.y < frame.top + border;
    bool bottom = point.y < frame.bottom && point.y >= frame.bottom - border;
    if (top && left) return HTTOPLEFT;
    if (top && right) return HTTOPRIGHT;
    if (bottom && left) return HTBOTTOMLEFT;
    if (bottom && right) return HTBOTTOMRIGHT;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    if (top) return HTTOP;
    if (bottom) return HTBOTTOM;
    return HTCLIENT;
  }
  return DefSubclassProc(window, message, wParam, lParam);
}

void attachChildSubclass() {
  if (!g_view) return;
  static std::set<HWND> visited;

  g_webviewChild = g_view->childWindow();
  if (g_webviewChild && visited.insert(g_webviewChild).second) {
    SetWindowSubclass(g_webviewChild, webViewChildProc, 1, 0);
  }

  // Chromium 内部还有渲染窗口，边框命中要把所有子窗口都挂上
  EnumChildWindows(
      g_window,
      [](HWND child, LPARAM) -> BOOL {
        if (visited.insert(child).second) {
          SetWindowSubclass(child, webViewChildProc, 1, 0);
        }
        return TRUE;
      },
      0);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_NCCALCSIZE:
      if (wParam == FALSE) break;
      return 0;

    case WM_NCACTIVATE:
      return TRUE;

    case WM_GETMINMAXINFO: {
      MINMAXINFO* info = reinterpret_cast<MINMAXINFO*>(lParam);
      UINT dpi = GetDpiForWindow(window);
      info->ptMinTrackSize.x = MulDiv(kMinWidth, dpi, 96);
      info->ptMinTrackSize.y = MulDiv(kMinHeight, dpi, 96);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    case WM_SIZE:
      if (g_view) g_view->setBounds(LOWORD(lParam), HIWORD(lParam));
      return 0;

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
      // 滚轮投递给键盘焦点窗口；焦点落在框架窗口时页面会「滚不动」
      if (g_view) {
        HWND child = g_view->childWindow();
        if (child) {
          SendMessageW(child, message, wParam, lParam);
          return 0;
        }
      }
      break;
    }

    case WM_SETFOCUS:
      if (g_view && IsWindowVisible(window)) g_view->focusWebView();
      break;

    case WM_CLOSE:
      if (g_quitting) break;
      if (g_closeToTray) {
        hideToTray();
        return 0;
      }
      beginQuit();
      return 0;

    case WM_TIMER:
      if (wParam == TIMER_SCHEDULE) {
        if (g_cleaning) {
          // 上一次还没结束就顺延一轮，避免并发清理
          applySchedule(true);
          return 0;
        }
        startClean("scheduled", g_config.strAt("depth", "light"));
        return 0;
      }
      if (wParam == TIMER_WATCH) {
        // 静默清理（启动器卡片）由另一个进程写结果，这里轮询文件及时刷新
        if (g_cleaning) return 0;
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (!GetFileAttributesExW(mc::gPaths.resultFile.c_str(), GetFileExInfoStandard,
                                  &attributes)) {
          return 0;
        }
        static ULONGLONG lastWrite = 0;
        ULONGLONG current = static_cast<ULONGLONG>(attributes.ftLastWriteTime.dwHighDateTime) << 32 |
                            attributes.ftLastWriteTime.dwLowDateTime;
        if (current == lastWrite) return 0;
        lastWrite = current;
        mc::Json data = mc::loadLastResult();
        if (!data.isObject()) return 0;
        std::string at = data.strAt("at");
        if (at.empty() || at == g_displayedAt) return 0;
        g_lastResult = data;
        g_displayedAt = at;
        if (g_view) {
          mc::Json payload = mc::Json::object();
          payload.set("result", data);
          g_view->postEvent("result:update", payload);
        }
        refreshTrayTip();
        return 0;
      }
      break;

    case WM_APP_SHOW:
      showMainWindow();
      return 0;

    case WM_APP_REPLY: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (text && g_view) g_view->postJson(*text);
      return 0;
    }

    case WM_APP_STEP: {
      std::unique_ptr<StepMessage> step(reinterpret_cast<StepMessage*>(lParam));
      if (step && g_view) {
        mc::Json payload = mc::Json::object();
        payload.set("index", step->index);
        if (step->kind == 0) {
          g_view->postEvent("step:start", payload);
        } else {
          payload.set("status", step->status);
          payload.set("message", step->message);
          g_view->postEvent("step:done", payload);
        }
      }
      return 0;
    }

    case WM_APP_CLEAN_DONE: {
      std::unique_ptr<mc::Json> payload(reinterpret_cast<mc::Json*>(lParam));
      g_cleaning = false;
      if (payload) {
        g_lastResult = *payload;
        g_displayedAt = g_lastResult.strAt("at");
        if (g_view) {
          mc::Json message = mc::Json::object();
          message.set("result", g_lastResult);
          message.set("mode", g_cleanMode);
          g_view->postEvent("clean:done", message);
        }
        refreshTrayTip();
        if (g_cleanMode == "scheduled" || g_cleanMode == "tray") {
          std::wstring title = g_cleanMode == "scheduled" ? L"定时内存清理完成" : L"内存清理完成";
          trayBalloon(title, qy::toWide(mc::summaryText(g_lastResult)), 4000);
        }
      }
      applySchedule(true);
      if (g_quitPending) {
        // 清理过程中点过退出：这一轮结束后才真正退出
        beginQuit();
      } else if (g_quitting) {
        removeTrayIcon();
        DestroyWindow(g_window);
      }
      return 0;
    }

    case WM_APP_RESULT_FILE: {
      mc::Json data = mc::loadLastResult();
      if (data.isObject() && g_view) {
        mc::Json payload = mc::Json::object();
        payload.set("result", data);
        g_view->postEvent("result:update", payload);
      }
      return 0;
    }

    case WM_APP_ATTACH_CHILD:
      attachChildSubclass();
      return 0;

    case WM_APP_TRAY:
      if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == WM_LBUTTONDBLCLK) {
        showMainWindow();
      } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
        showTrayMenu();
      }
      return 0;

    case WM_COMMAND:
      switch (LOWORD(wParam)) {
        case ID_TRAY_SHOW:
          showMainWindow();
          return 0;
        case ID_TRAY_CLEAN:
          startClean("tray", g_config.strAt("depth", "light"));
          return 0;
        case ID_TRAY_DEPTH:
          toggleDepth();
          return 0;
        case ID_TRAY_PAUSE:
          toggleSchedule();
          return 0;
        case ID_TRAY_QUIT:
          beginQuit();
          return 0;
        default:
          break;
      }
      break;

    case WM_DESTROY:
      g_stopping = true;
      removeTrayIcon();
      PostQuitMessage(0);
      return 0;

    default:
      break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

/* -------------------------------------------------------------- 创建窗口 */

HWND createMainWindow(HINSTANCE instance) {
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = nullptr;
  windowClass.lpszClassName = mc::kWindowClass;
  RegisterClassExW(&windowClass);

  UINT dpi = GetDpiForSystem();
  int width = MulDiv(kDefaultWidth, dpi, 96);
  int height = MulDiv(kDefaultHeight, dpi, 96);

  RECT workArea{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  int x = workArea.left + (workArea.right - workArea.left - width) / 2;
  int y = workArea.top + (workArea.bottom - workArea.top - height) / 2;

  HWND window = CreateWindowExW(0, mc::kWindowClass, mc::kAppName,
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_CLIPCHILDREN, x,
                                y, width, height, nullptr, nullptr, instance, nullptr);
  if (!window) return nullptr;

  applyBackdrop(window);
  HICON icon = trayIconHandle();
  if (icon) {
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
  }
  return window;
}

std::string buildBootScript() {
  mc::Json boot = mc::Json::object();
  boot.set("config", g_config);
  boot.set("memory", memoryJson());
  boot.set("admin", mc::isAdmin());
  boot.set("steps", stepsJson());
  boot.set("lastResult", g_lastResult);
  boot.set("trayAvailable", true);
  return "window.__mcBoot=" + boot.dump(0) + ";";
}

/* ------------------------------------------------------------ 静默清理 */

int runHeadlessClean(const std::wstring& reportPath, const std::string& depth) {
  std::string useDepth = depth;
  if (useDepth != "light" && useDepth != "deep") useDepth = g_config.strAt("depth", "light");
  mc::Json result = mc::runCleanup(useDepth, mc::CleanCallbacks());
  mc::Json saved = mc::saveResult(result, "silent");
  if (!reportPath.empty()) mc::writeReport(reportPath, saved);
  qy::appendLog(mc::gPaths.logsDir, "app",
                "headless clean depth=" + useDepth + " delta=" +
                    std::to_string(static_cast<long long>(saved.numAt("delta", 0))));
  return 0;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  g_instance = instance;
  mc::gPaths = mc::resolvePaths();

  bool headless = false;
  std::wstring reportPath;
  std::string depth;

  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; ++i) {
    std::wstring arg = argv[i];
    if (arg == L"--clean") {
      headless = true;
    } else if (arg == L"--ui") {
      headless = false;
    } else if (arg == L"--depth" && i + 1 < argc) {
      std::wstring value = argv[++i];
      for (auto& c : value) c = static_cast<wchar_t>(towlower(c));
      depth = value == L"deep" ? "deep" : "light";
    } else if (arg == L"--report" && i + 1 < argc) {
      reportPath = argv[++i];
    }
  }
  if (argv) LocalFree(argv);

  g_config = mc::loadConfig();

  if (headless) {
    return runHeadlessClean(reportPath, depth);
  }

  // 高分屏下按物理像素布局，避免 UI 被系统拉伸
  typedef BOOL(WINAPI * SetDpiAwarenessFn)(HANDLE);
  if (auto setDpi = reinterpret_cast<SetDpiAwarenessFn>(
          GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
    setDpi(reinterpret_cast<HANDLE>(-4));  // PER_MONITOR_AWARE_V2
  } else {
    SetProcessDPIAware();
  }

  if (FAILED(OleInitialize(nullptr))) return 1;

  // 单实例：普通用户没有 SeCreateGlobalPrivilege，Global\ 对象可能创建失败，
  // 因此先试全局，拿不到句柄再退回当前会话的 Local\ 命名空间
  bool alreadyRunning = false;
  {
    const wchar_t* names[] = {L"Global\\MemClean.Native.Mutex",
                              L"Local\\MemClean.Native.Mutex"};
    for (const wchar_t* name : names) {
      g_singleMutex = CreateMutexW(nullptr, TRUE, name);
      if (!g_singleMutex) continue;
      alreadyRunning = GetLastError() == ERROR_ALREADY_EXISTS;
      qy::appendLog(mc::gPaths.logsDir, "app",
                    std::string("single instance mutex=") + qy::toUtf8(name));
      break;
    }
  }
  if (alreadyRunning) {
    if (HWND existing = FindWindowW(mc::kWindowClass, nullptr)) {
      PostMessageW(existing, WM_APP_SHOW, 0, 0);
    }
    CloseHandle(g_singleMutex);
    OleUninitialize();
    return 0;
  }

  qy::ensureDir(mc::gPaths.dataDir);
  qy::ensureDir(mc::gPaths.logsDir);
  g_lastResult = mc::loadLastResult();
  if (g_lastResult.isObject()) g_displayedAt = g_lastResult.strAt("at");

  qy::appendLog(mc::gPaths.logsDir, "app",
                "start native build, appDir=" + qy::toUtf8(mc::gPaths.appDir));

  g_window = createMainWindow(instance);
  if (!g_window) return 1;

  ShowWindow(g_window, SW_SHOWNORMAL);
  UpdateWindow(g_window);

  addTrayIcon();
  applySchedule(true);
  SetTimer(g_window, TIMER_WATCH, 1000, nullptr);

  g_view = std::make_unique<mc::WebViewHost>();
  g_view->setRequestHandler(handleRequest);
  std::wstring cacheDir = qy::joinPath(mc::gPaths.dataDir, L"WebView2");
  std::wstring error;
  if (!g_view->start(g_window, mc::gPaths.pageDir, cacheDir, qy::toWide(buildBootScript()),
                     &error)) {
    MessageBoxW(g_window, error.empty() ? L"WebView2 初始化失败" : error.c_str(), L"内存清理",
                MB_ICONERROR);
  }

  RECT client{};
  GetClientRect(g_window, &client);
  g_view->setBounds(client.right - client.left, client.bottom - client.top);

  // WebView2 子窗口要等控制器创建完成后才存在，延迟挂接边框命中测试
  std::thread([]() {
    for (int i = 0; i < 60; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (g_view && g_view->childWindow()) break;
    }
    if (!g_stopping.load()) PostMessageW(g_window, WM_APP_ATTACH_CHILD, 0, 0);
  }).detach();

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  g_stopping = true;
  if (g_view) g_view->stop();
  g_view.reset();
  if (g_singleMutex) CloseHandle(g_singleMutex);
  OleUninitialize();
  return 0;
}
