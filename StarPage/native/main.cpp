// 星页原生版：Win32 无边框窗口 + 系统材质 + 托盘 + 全局快捷键，界面仍是原来的 HTML/CSS/JS。
#include <windows.h>
#include <windowsx.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cwctype>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// 未公开接口与 COM 引用计数实现的兼容性告警
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"

#include "starpage.h"
#include "util.h"
#include "webview_host.h"

namespace {

const UINT WM_APP_SHOW = WM_APP + 1;
const UINT WM_APP_TRAY = WM_APP + 2;
const UINT WM_APP_REPLY = WM_APP + 3;
const UINT WM_APP_ATTACH_CHILD = WM_APP + 4;
const UINT WM_APP_SYNC_STATUS = WM_APP + 5;
const UINT WM_APP_QUIT_NOW = WM_APP + 6;
const UINT WM_APP_STORE_REMOTE = WM_APP + 7;

const UINT TRAY_UID = 1;
const UINT ID_TRAY_SHOW = 1;
const UINT ID_TRAY_QUICK = 2;
const UINT ID_TRAY_CLOSE_TO_TRAY = 3;
const UINT ID_TRAY_QUIT = 4;

const int kMinWidth = 880;
const int kMinHeight = 560;
const int kDefaultWidth = 1180;
const int kDefaultHeight = 780;

const UINT kHotkeyId = 0x5350;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HWND g_webviewChild = nullptr;
HICON g_trayIcon = nullptr;
HANDLE g_singleMutex = nullptr;
bool g_quitting = false;
bool g_trayAdded = false;
bool g_accentApplied = false;
bool g_fitToScreen = false;
bool g_pendingMaximized = false;  // 上次退出时是最大化状态，建窗后补上
bool g_closeToTray = false;
bool g_quickNoteFocus = true;
bool g_trayVisible = false;
std::wstring g_quickKey;
std::string g_sysAppearance = "dark";
COLORREF g_fallbackBg = RGB(0x14, 0x16, 0x1C);
RECT g_restoreRect{};
RECT g_fitRect{};

std::unique_ptr<sp::App> g_app;
std::unique_ptr<sp::WebViewHost> g_view;

/* ------------------------------------------------------- 异步任务计数
   数据类请求都在临时线程里跑，它们捕获的是裸 App*。退出时必须等这些线程
   全部结束再析构 App，否则会访问已释放对象（关闭瞬间保存/上传正在跑就会崩）。 */
std::mutex g_taskMutex;
std::condition_variable g_taskCv;
int g_taskCount = 0;

void taskBegin() {
  std::lock_guard<std::mutex> lock(g_taskMutex);
  ++g_taskCount;
}

void taskEnd() {
  std::lock_guard<std::mutex> lock(g_taskMutex);
  if (--g_taskCount == 0) g_taskCv.notify_all();
}

struct TaskGuard {
  TaskGuard() = default;
  ~TaskGuard() { taskEnd(); }
};

void waitTasks(int timeoutMs) {
  std::unique_lock<std::mutex> lock(g_taskMutex);
  g_taskCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                    []() { return g_taskCount == 0; });
}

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

  // 34 = DWMWA_BORDER_COLOR。Win11 默认给带背板的窗口描一条浅色 1px 边框，
  // 深色页面上看着像一圈白边，这里显式关掉（DWMWA_COLOR_NONE = 0xFFFFFFFE）。
  DWORD borderNone = 0xFFFFFFFEu;
  DwmSetWindowAttribute(window, 34, &borderNone, sizeof(borderNone));

  HRESULT result = E_FAIL;
  if (systemBuild() >= 22000) {
    // DWMWA_SYSTEMBACKDROP_TYPE + DWMSBT_MAINWINDOW（云母），与 Electron 版一致
    int backdrop = 2;
    result = DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop));
  }

  // Win10 / 老版本 Win11 回退到未公开的亚克力接口
  typedef BOOL(WINAPI * SetCompositionFn)(HWND, CompositionAttribDataLocal*);
  auto setComposition = reinterpret_cast<SetCompositionFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
  bool accent = false;
  if (setComposition && FAILED(result)) {
    AccentPolicyLocal policy{};
    policy.state = 4;                    // ACCENT_ENABLE_ACRYLICBLURBEHIND
    policy.flags = 2;
    policy.gradientColor = 0xB01C1614;   // ABGR，略偏冷
    CompositionAttribDataLocal data{};
    data.attribute = 19;                 // WCA_ACCENT_POLICY
    data.data = &policy;
    data.size = sizeof(policy);
    accent = setComposition(window, &data) != FALSE;
  }
  g_accentApplied = SUCCEEDED(result) || accent;

  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "backdrop hr=0x%08lX acrylic=%d",
                static_cast<unsigned long>(result), accent ? 1 : 0);
  if (g_app) qy::appendLog(g_app->logsDir(), "window", buffer);
}

std::string readSystemAppearance() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER,
                    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                    KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
    return "dark";
  }
  DWORD value = 1;
  DWORD size = sizeof(value);
  DWORD type = REG_DWORD;
  std::string appearance = "dark";
  if (RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, &type,
                       reinterpret_cast<LPBYTE>(&value), &size) == ERROR_SUCCESS) {
    appearance = value ? "light" : "dark";
  }
  RegCloseKey(key);
  return appearance;
}

void applyAppearance(const std::string& appearance, const std::string& bg) {
  // DWM 沉浸式深色标题栏（无边框窗口也影响系统绘制的边框/阴影颜色）
  BOOL dark = appearance == "light" ? FALSE : TRUE;
  DwmSetWindowAttribute(g_window, 20, &dark, sizeof(dark));

  std::string background = bg;
  if (background.size() == 7 && background[0] == '#') {
    auto hex = [](char c, int fallback) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return fallback;
    };
    int r = hex(background[1], 0) * 16 + hex(background[2], 0);
    int g = hex(background[3], 0) * 16 + hex(background[4], 0);
    int b = hex(background[5], 0) * 16 + hex(background[6], 0);
    g_fallbackBg = RGB(r, g, b);
  }
  if (!g_accentApplied && g_window) InvalidateRect(g_window, nullptr, TRUE);
}

/* ---------------------------------------------------------------- 托盘 */

HICON trayIconHandle() {
  HICON icon = static_cast<HICON>(LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)));
  if (icon) return icon;
  return LoadIconW(nullptr, IDI_APPLICATION);
}

void addTrayIcon() {
  if (g_trayAdded || !g_window) return;
  g_trayIcon = trayIconHandle();
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  data.uCallbackMessage = WM_APP_TRAY;
  data.hIcon = g_trayIcon;
  wcsncpy_s(data.szTip, L"星页 · 本地笔记", _TRUNCATE);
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

void showTrayMenu() {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示主窗口");
  AppendMenuW(menu, MF_STRING, ID_TRAY_QUICK, L"快速记一笔");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (g_closeToTray ? MF_CHECKED : MF_UNCHECKED),
              ID_TRAY_CLOSE_TO_TRAY, L"关闭时最小化到托盘");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"退出星页");

  POINT cursor{};
  GetCursorPos(&cursor);
  SetForegroundWindow(g_window);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, cursor.x, cursor.y, 0,
                 g_window, nullptr);
  DestroyMenu(menu);
}

/* -------------------------------------------------------------- 窗口行为 */

/* -------------------------------------------------------- 窗口位置持久化 */

std::wstring windowStateFile() {
  return g_app ? qy::joinPath(g_app->dataDir(), L"window.json") : std::wstring();
}

/** 退出 / 拖动结束时记下窗口矩形，下次启动原地恢复，而不是每次都回到居中 */
void saveWindowState() {
  if (!g_app || !g_window) return;
  RECT frame{};
  if (g_fitToScreen) {
    frame = g_restoreRect;
  } else {
    GetWindowRect(g_window, &frame);
  }
  if (frame.right <= frame.left || frame.bottom <= frame.top) return;

  qy::Json state = qy::Json::object();
  state.set("x", static_cast<double>(frame.left));
  state.set("y", static_cast<double>(frame.top));
  state.set("width", static_cast<double>(frame.right - frame.left));
  state.set("height", static_cast<double>(frame.bottom - frame.top));
  state.set("maximized", g_fitToScreen);
  qy::writeTextFile(windowStateFile(), state.dump(2));
}

/** 读回上次的矩形；落在已拔掉的显示器上（MonitorFromRect 找不到）就忽略 */
bool loadWindowState(RECT* rect, bool* maximized) {
  *maximized = false;
  if (windowStateFile().empty()) return false;
  qy::Json state = qy::Json::parse(qy::readTextFile(windowStateFile()));
  if (!state.isObject()) return false;

  int x = static_cast<int>(state.numAt("x", 0));
  int y = static_cast<int>(state.numAt("y", 0));
  int width = static_cast<int>(state.numAt("width", 0));
  int height = static_cast<int>(state.numAt("height", 0));
  if (width < 400 || height < 300) return false;

  RECT candidate{x, y, x + width, y + height};
  if (!MonitorFromRect(&candidate, MONITOR_DEFAULTTONULL)) return false;
  *rect = candidate;
  *maximized = state.boolAt("maximized", false);
  return true;
}

void pushMaximizedState() {
  if (!g_view) return;
  qy::Json payload = qy::Json::object();
  payload.set("value", g_fitToScreen);
  g_view->postEvent("win:maximized", payload);
}

void showMainWindow() {
  if (!g_window) return;
  bool wasHidden = !IsWindowVisible(g_window);
  if (IsIconic(g_window)) ShowWindow(g_window, SW_RESTORE);
  ShowWindow(g_window, SW_SHOWNORMAL);
  SetForegroundWindow(g_window);
  if (g_view) g_view->focusWebView();

  // 材质窗口隐藏再显示时 DWM 需要一次重绘才会重新合成；
  // 只请求重绘、不动位置，避免多次「隐藏→显示」把窗口挤着跑偏
  if (wasHidden) {
    SetWindowPos(g_window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    RedrawWindow(g_window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    DwmFlush();
  }
}

void quickNote() {
  if (!g_window) return;
  showMainWindow();
  if (g_view) {
    qy::Json payload = qy::Json::object();
    payload.set("focus", g_quickNoteFocus);
    g_view->postEvent("app:quick-note", payload);
  }
}

void beginQuit() {
  if (g_quitting) return;
  g_quitting = true;
  removeTrayIcon();
  saveWindowState();
  // 页面收到 before-quit 会同步落盘最后一次输入，再回一条 quit-ready；
  // 收不到回执时用这个定时器兜底，避免关不掉窗口
  if (g_view) g_view->postEvent("app:before-quit", qy::Json::object());
  SetTimer(g_window, 1, 1200, nullptr);
}

void finishQuit() {
  if (!g_window) return;
  KillTimer(g_window, 1);
  DestroyWindow(g_window);
}

void hideToTray() {
  if (!g_window) return;
  if (g_view) g_view->postEvent("app:before-hide", qy::Json::object());
  ShowWindow(g_window, SW_HIDE);
}

bool isMaximizedState() { return g_fitToScreen; }

bool toggleFitToScreen() {
  if (!g_window) return false;
  if (g_fitToScreen) {
    g_fitToScreen = false;
    SetWindowPos(g_window, nullptr, g_restoreRect.left, g_restoreRect.top,
                 g_restoreRect.right - g_restoreRect.left, g_restoreRect.bottom - g_restoreRect.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    pushMaximizedState();
    return false;
  }

  MONITORINFO info{};
  info.cbSize = sizeof(info);
  HMONITOR monitor = MonitorFromWindow(g_window, MONITOR_DEFAULTTONEAREST);
  GetMonitorInfoW(monitor, &info);

  RECT current{};
  GetWindowRect(g_window, &current);
  g_restoreRect = current;
  g_fitRect = info.rcWork;
  g_fitToScreen = true;
  SetWindowPos(g_window, nullptr, g_fitRect.left, g_fitRect.top,
               g_fitRect.right - g_fitRect.left, g_fitRect.bottom - g_fitRect.top,
               SWP_NOZORDER | SWP_NOACTIVATE);
  pushMaximizedState();
  return true;
}

/* ---------------------------------------------------------- 全局快捷键 */

bool parseAccelerator(const std::wstring& accelerator, UINT* mods, UINT* vk) {
  *mods = 0;
  *vk = 0;
  std::wstring text = accelerator;
  std::vector<std::wstring> parts;
  size_t start = 0;
  while (start <= text.size()) {
    size_t plus = text.find(L'+', start);
    std::wstring part = text.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start);
    if (!part.empty()) parts.push_back(part);
    if (plus == std::wstring::npos) break;
    start = plus + 1;
  }
  if (parts.empty()) return false;

  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    std::wstring lower = parts[i];
    for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
    if (lower == L"control" || lower == L"ctrl") *mods |= MOD_CONTROL;
    else if (lower == L"alt") *mods |= MOD_ALT;
    else if (lower == L"shift") *mods |= MOD_SHIFT;
    else if (lower == L"win" || lower == L"super" || lower == L"meta") *mods |= MOD_WIN;
    else return false;
  }

  std::wstring key = parts.back();
  if (key.size() == 1) {
    wchar_t c = static_cast<wchar_t>(towupper(key[0]));
    if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) {
      *vk = c;
      return true;
    }
  }
  std::wstring lower = key;
  for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
  if (lower.size() >= 2 && lower[0] == L'f') {
    int number = _wtoi(lower.c_str() + 1);
    if (number >= 1 && number <= 24) {
      *vk = VK_F1 + number - 1;
      return true;
    }
  }
  if (lower == L"space") *vk = VK_SPACE;
  else if (lower == L"enter" || lower == L"return") *vk = VK_RETURN;
  else if (lower == L"tab") *vk = VK_TAB;
  else if (lower == L"esc" || lower == L"escape") *vk = VK_ESCAPE;
  else return false;
  return *vk != 0;
}

bool registerQuickKey(const std::wstring& accelerator) {
  UnregisterHotKey(g_window, kHotkeyId);
  g_quickKey = accelerator;
  if (accelerator.empty()) return true;
  UINT mods = 0;
  UINT vk = 0;
  if (!parseAccelerator(accelerator, &mods, &vk)) return false;
  return RegisterHotKey(g_window, kHotkeyId, mods, vk) != FALSE;
}

void syncTrayIcon(bool enabled) {
  if (enabled) {
    addTrayIcon();
  } else {
    removeTrayIcon();
  }
  g_trayVisible = enabled;
}

/* --------------------------------------------------------------- 请求分发 */

void postResult(long long id, const qy::Json& result) {
  if (g_view) g_view->postReply(id, result);
}

void handleRequest(long long id, const std::string& method, const qy::Json& args) {
  // 窗口 / 托盘 / 快捷键指令必须在 UI 线程处理
  if (method == "win:minimize") {
    PostMessageW(g_window, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    postResult(id, qy::Json(true));
    return;
  }
  if (method == "win:close") {
    postResult(id, qy::Json(true));
    PostMessageW(g_window, WM_CLOSE, 0, 0);
    return;
  }
  if (method == "win:hide") {
    postResult(id, qy::Json(true));
    hideToTray();
    return;
  }
  if (method == "app:quit") {
    postResult(id, qy::Json(true));
    beginQuit();
    return;
  }
  if (method == "app:quit-ready") {
    postResult(id, qy::Json(true));
    if (g_quitting) PostMessageW(g_window, WM_APP_QUIT_NOW, 0, 0);
    return;
  }
  if (method == "win:toggle-maximize") {
    postResult(id, qy::Json(toggleFitToScreen()));
    return;
  }
  if (method == "win:is-maximized") {
    postResult(id, qy::Json(isMaximizedState()));
    return;
  }
  if (method == "win:drag") {
    postResult(id, qy::Json(true));
    ReleaseCapture();
    SendMessageW(g_window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return;
  }
  if (method == "win:capabilities") {
    qy::Json result = qy::Json::object();
    result.set("platform", "win32");
    result.set("build", static_cast<double>(systemBuild()));
    bool modern = systemBuild() >= 22000;
    result.set("acrylic", modern);
    result.set("mica", modern);
    result.set("natOpacity", true);
    result.set("tray", true);
    postResult(id, result);
    return;
  }
  if (method == "theme:set") {
    std::string appearance = args.strAt("appearance") == "light" ? "light" : "dark";
    applyAppearance(appearance, args.strAt("bg"));
    postResult(id, qy::Json(true));
    return;
  }
  if (method == "settings:sync") {
    g_closeToTray = args.boolAt("closeToTray", false);
    g_quickNoteFocus = args.boolAt("quickNoteFocus", true);
    bool wantTray = args.boolAt("tray", false);
    if (wantTray != g_trayVisible) syncTrayIcon(wantTray);
    std::string key = args.strAt("quickKey");
    if (!key.empty() && qy::toWide(key) != g_quickKey) {
      bool ok = registerQuickKey(qy::toWide(key));
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "hotkey %s registered=%d", key.c_str(), ok ? 1 : 0);
      qy::appendLog(g_app->logsDir(), "hotkey", buffer);
    }
    postResult(id, qy::Json(true));
    return;
  }
  if (method == "shortcut:set") {
    std::string key = args.strAt("accelerator");
    bool registered = registerQuickKey(qy::toWide(key));
    qy::Json result = qy::Json::object();
    result.set("ok", true);
    result.set("registered", registered);
    result.set("accelerator", key);
    postResult(id, result);
    return;
  }
  if (method == "shortcut:get") {
    qy::Json result = qy::Json::object();
    result.set("accelerator", qy::toUtf8(g_quickKey));
    postResult(id, result);
    return;
  }
  if (method == "tray:set") {
    bool on = args.boolAt("on", false);
    syncTrayIcon(on);
    qy::Json result = qy::Json::object();
    result.set("ok", true);
    result.set("tray", on);
    postResult(id, result);
    return;
  }

  // 其余都是数据 / 网络操作，放到工作线程，避免阻塞界面
  sp::App* app = g_app.get();
  HWND window = g_window;
  taskBegin();  // 先计数再起线程：线程还没跑到 guard 析构时绝不会被漏算
  std::thread([app, window, id, method, args]() {
    TaskGuard guard;  // 退出路径等待计数器归零，保证 App 生命周期
    qy::Json result;
    if (method == "store:load") {
      result = app->loadStore();
    } else if (method == "store:save" || method == "store:save-sync") {
      result = app->saveStore(args);
    } else if (method == "store:save-delta") {
      result = app->saveDelta(args);
    } else if (method == "attach:save") {
      result = app->attachSave(args);
    } else if (method == "attach:base") {
      result = app->attachBase();
    } else if (method == "attach:open-folder") {
      result = app->attachOpenFolder();
    } else if (method == "attach:list-orphans") {
      result = app->attachListOrphans();
    } else if (method == "attach:prune") {
      result = app->attachPrune(args);
    } else if (method == "auth:state") {
      result = app->authState();
    } else if (method == "auth:login") {
      result = app->login(args);
      PostMessageW(window, WM_APP_SYNC_STATUS, 1, 0);
    } else if (method == "auth:logout") {
      result = app->logout();
    } else if (method == "sync:now") {
      result = app->syncNow();
    } else if (method == "sync:status") {
      result = app->authState();
    } else {
      result = qy::Json::object();
      result.set("ok", false);
      result.set("message", "未知指令：" + method);
    }

    qy::Json message = qy::Json::object();
    message.set("id", static_cast<double>(id));
    message.set("ok", true);
    message.set("result", result);
    std::string text = message.dump(0);
    PostMessageW(window, WM_APP_REPLY, 0, reinterpret_cast<LPARAM>(new std::string(text)));
  }).detach();
}

/* ---------------------------------------------------------------- 窗口过程 */

LRESULT CALLBACK webViewChildProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR, DWORD_PTR) {
  if (message == WM_NCHITTEST && g_window) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (!g_fitToScreen) {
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
    }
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
    case WM_NCCALCSIZE: {
      if (wParam == FALSE) break;
      if (g_fitToScreen) {
        NCCALCSIZE_PARAMS* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
        int frame = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
        params->rgrc[0].left += frame;
        params->rgrc[0].right -= frame;
        params->rgrc[0].top += frame;
        params->rgrc[0].bottom -= frame;
      }
      return 0;
    }

    case WM_NCACTIVATE:
      return TRUE;

    case WM_GETMINMAXINFO: {
      MINMAXINFO* info = reinterpret_cast<MINMAXINFO*>(lParam);
      UINT dpi = GetDpiForWindow(window);
      info->ptMinTrackSize.x = MulDiv(kMinWidth, dpi, 96);
      info->ptMinTrackSize.y = MulDiv(kMinHeight, dpi, 96);
      return 0;
    }

    case WM_ERASEBKGND: {
      if (g_accentApplied) return 1;
      RECT rect{};
      GetClientRect(window, &rect);
      HBRUSH brush = CreateSolidBrush(g_fallbackBg);
      FillRect(reinterpret_cast<HDC>(wParam), &rect, brush);
      DeleteObject(brush);
      return 1;
    }

    case WM_SIZE: {
      if (g_view) g_view->setBounds(LOWORD(lParam), HIWORD(lParam));
      return 0;
    }

    case WM_DPICHANGED: {
      // 进程是 PER_MONITOR_AWARE_V2，跨到不同缩放比例的显示器时按系统建议的矩形重排，
      // 否则 WebView 的物理像素尺寸会和窗口对不上，界面被裁或留白
      RECT* suggested = reinterpret_cast<RECT*>(lParam);
      if (suggested) {
        SetWindowPos(window, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }

    case WM_EXITSIZEMOVE:
      if (!g_fitToScreen) saveWindowState();
      return 0;

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
      // 滚轮投递给键盘焦点窗口；焦点落在框架窗口时页面会“滚不动”，
      // 统一转发给 WebView2 子窗口（lParam 本身是屏幕坐标，原样透传）。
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

    case WM_CLOSE: {
      if (g_quitting) break;
      if (g_closeToTray) {
        hideToTray();
        return 0;
      }
      beginQuit();
      return 0;
    }

    case WM_TIMER:
      if (wParam == 1) {
        finishQuit();
        return 0;
      }
      break;

    case WM_APP_QUIT_NOW:
      // 页面已经把最后一次输入写回磁盘，可以真正销毁窗口了
      finishQuit();
      return 0;

    case WM_HOTKEY:
      if (wParam == kHotkeyId) {
        quickNote();
        return 0;
      }
      break;

    case WM_SETTINGCHANGE: {
      if (lParam && wcscmp(reinterpret_cast<LPCWSTR>(lParam), L"ImmersiveColorSet") == 0) {
        std::string appearance = readSystemAppearance();
        if (appearance != g_sysAppearance) {
          g_sysAppearance = appearance;
          if (g_view) {
            qy::Json payload = qy::Json::object();
            payload.set("appearance", appearance);
            g_view->postEvent("sys:appearance", payload);
          }
        }
      }
      return 0;
    }

    case WM_APP_SHOW:
      showMainWindow();
      return 0;

    case WM_APP_REPLY: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (text && g_view) g_view->postJson(*text);
      return 0;
    }

    case WM_APP_SYNC_STATUS:
      if (g_view) {
        qy::Json payload = qy::Json::object();
        payload.set("status", g_app->authState());
        g_view->postEvent("sync:status", payload);
        if (wParam == 1) {
          // 登录 / 换账号后附件目录变了，资源处理器跟着切
          g_view->setAttachDir(g_app->attachDir());
          qy::Json base = qy::Json::object();
          base.set("baseUrl", qy::toUtf8(g_app->attachBaseUrl()));
          g_view->postEvent("attach:base", base);
        }
      }
      return 0;

    case WM_APP_STORE_REMOTE:
      // 别的设备推过改动，库已合并写回本地，让页面重新载入
      if (g_view) {
        qy::Json payload = qy::Json::object();
        payload.set("reason", "remote");
        g_view->postEvent("store:remote", payload);
      }
      return 0;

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
        case ID_TRAY_QUICK:
          quickNote();
          return 0;
        case ID_TRAY_CLOSE_TO_TRAY:
          // 设置以渲染侧为唯一写入方：翻转动作交给页面，再同步回来
          if (g_view) g_view->postEvent("tray:toggle-close-to-tray", qy::Json::object());
          return 0;
        case ID_TRAY_QUIT:
          beginQuit();
          return 0;
        default:
          break;
      }
      break;

    case WM_DESTROY:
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
  windowClass.lpszClassName = sp::kWindowClass;
  RegisterClassExW(&windowClass);

  UINT dpi = GetDpiForSystem();
  RECT saved{};
  bool maximized = false;
  bool restored = loadWindowState(&saved, &maximized);
  if (!restored) {
    int width = MulDiv(kDefaultWidth, dpi, 96);
    int height = MulDiv(kDefaultHeight, dpi, 96);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    saved.left = workArea.left + (workArea.right - workArea.left - width) / 2;
    saved.top = workArea.top + (workArea.bottom - workArea.top - height) / 2;
    saved.right = saved.left + width;
    saved.bottom = saved.top + height;
  }
  g_restoreRect = saved;
  g_pendingMaximized = maximized;

  HWND window = CreateWindowExW(0, sp::kWindowClass, sp::kAppName,
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                    WS_CLIPCHILDREN,
                                saved.left, saved.top, saved.right - saved.left,
                                saved.bottom - saved.top, nullptr, nullptr, instance, nullptr);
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
  qy::Json boot = qy::Json::object();
  std::string theme = g_app->initialTheme();
  boot.set("theme", theme);
  boot.set("glow", g_app->initialGlow());
  boot.set("sysAppearance", g_sysAppearance);
  boot.set("attachBase", qy::toUtf8(g_app->attachBaseUrl()));
  return "window.__spBoot=" + boot.dump(0) + ";";
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  g_instance = instance;

  // 高分屏下按物理像素布局，避免 UI 被系统拉伸
  typedef BOOL(WINAPI * SetDpiAwarenessFn)(HANDLE);
  if (auto setDpi = reinterpret_cast<SetDpiAwarenessFn>(
          GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
    setDpi(reinterpret_cast<HANDLE>(-4));  // PER_MONITOR_AWARE_V2
  } else {
    SetProcessDPIAware();
  }

  if (FAILED(OleInitialize(nullptr))) return 1;

  // Global\ 需要 SeCreateGlobalPrivilege，普通用户会直接失败；
  // 退回 Local\ 命名空间，单实例语义在单机登录会话内仍然成立
  g_singleMutex = CreateMutexW(nullptr, TRUE, L"Global\\StarPage.Native.Mutex");
  DWORD mutexError = g_singleMutex ? GetLastError() : ERROR_ACCESS_DENIED;
  if (!g_singleMutex) {
    g_singleMutex = CreateMutexW(nullptr, TRUE, L"Local\\StarPage.Native.Mutex");
    mutexError = g_singleMutex ? GetLastError() : ERROR_ACCESS_DENIED;
  }
  if (g_singleMutex && mutexError == ERROR_ALREADY_EXISTS) {
    if (HWND existing = FindWindowW(sp::kWindowClass, nullptr)) {
      PostMessageW(existing, WM_APP_SHOW, 0, 0);
    }
    return 0;
  }

  g_app = std::make_unique<sp::App>();
  std::wstring error;
  if (!g_app->init(&error)) {
    MessageBoxW(nullptr, error.empty() ? L"数据目录初始化失败" : error.c_str(), L"星页",
                MB_ICONERROR);
    return 1;
  }
  qy::appendLog(g_app->logsDir(), "app",
                "start native build, dataDir=" + qy::toUtf8(g_app->dataDir()));
  {
    std::wstring page = g_app->pageDir();
    bool hasPage = qy::fileExists(qy::joinPath(page, L"index.html"));
    qy::appendLog(g_app->logsDir(), "app",
                  "pageDir=" + qy::toUtf8(page) + (hasPage ? "" : " (index.html 缺失，页面会是空白)"));
  }
  g_sysAppearance = readSystemAppearance();

  qy::Json settings = g_app->settingsMirror();
  g_closeToTray = settings.boolAt("closeToTray", false);
  g_quickNoteFocus = settings.boolAt("quickNoteFocus", true);
  g_trayVisible = settings.boolAt("tray", false);
  g_quickKey = qy::toWide(settings.strAt("quickKey", "Control+Alt+N"));

  g_window = createMainWindow(instance);
  if (!g_window) return 1;

  applyAppearance(settings.has("followSystem") && settings.boolAt("followSystem", false)
                      ? g_sysAppearance
                      : std::string(sp::themeAppearance(g_app->initialTheme())),
                  sp::themeBackground(g_app->initialTheme()));

  ShowWindow(g_window, SW_SHOWNORMAL);
  UpdateWindow(g_window);

  if (g_pendingMaximized) {
    g_pendingMaximized = false;
    toggleFitToScreen();
  }

  if (g_trayVisible) addTrayIcon();
  registerQuickKey(g_quickKey);

  g_app->setStatusCallback([]() { PostMessageW(g_window, WM_APP_SYNC_STATUS, 0, 0); });
  g_app->setStoreChangedCallback([]() { PostMessageW(g_window, WM_APP_STORE_REMOTE, 0, 0); });
  g_app->requestHealthCheck();

  g_view = std::make_unique<sp::WebViewHost>();
  g_view->setRequestHandler(handleRequest);
  g_view->setAttachDir(g_app->attachDir());
  std::wstring cacheDir = qy::joinPath(g_app->dataDir(), L"WebView2");
  if (!g_view->start(g_window, g_app->pageDir(), cacheDir, qy::toWide(buildBootScript()), &error)) {
    MessageBoxW(g_window, error.empty() ? L"WebView2 初始化失败" : error.c_str(), L"星页",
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
    PostMessageW(g_window, WM_APP_ATTACH_CHILD, 0, 0);
  }).detach();

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  UnregisterHotKey(g_window, kHotkeyId);
  if (g_view) g_view->stop();
  g_view.reset();
  // 等临时线程全部退出（最多 5 秒）再析构 App，避免关闭瞬间的保存/上传访问已释放对象
  waitTasks(5000);
  g_app->shutdown();
  g_app.reset();
  if (g_trayIcon) DestroyIcon(g_trayIcon);
  if (g_singleMutex) CloseHandle(g_singleMutex);
  OleUninitialize();
  return 0;
}
