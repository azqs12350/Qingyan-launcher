#include <windows.h>
#include <windowsx.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>

#include <memory>
#include <set>
#include <string>
#include <thread>
#include <chrono>

// 未公开接口与 COM 引用计数实现的兼容性告警
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"

#include "launcher.h"
#include "util.h"
#include "webview_host.h"

namespace {

const UINT WM_APP_SHOW = WM_APP + 1;
const UINT WM_APP_TRAY = WM_APP + 2;
const UINT WM_APP_REPLY = WM_APP + 3;
const UINT WM_APP_ICON_CHANGED = WM_APP + 4;
const UINT WM_APP_ATTACH_CHILD = WM_APP + 5;

const UINT TRAY_UID = 1;
const UINT ID_TRAY_SHOW = 1;
const UINT ID_TRAY_DATA = 2;
const UINT ID_TRAY_QUIT = 3;

const int kMinWidth = 1024;
const int kMinHeight = 660;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HWND g_webviewChild = nullptr;
HWND g_trayWindow = nullptr;
HANDLE g_singleMutex = nullptr;
HICON g_appIcon = nullptr;
HICON g_trayIcon = nullptr;
bool g_quitting = false;
bool g_trayAdded = false;
bool g_acrylicApplied = false;

std::unique_ptr<qy::Launcher> g_launcher;
std::unique_ptr<qy::WebViewHost> g_webView;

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

// Win10 的亚克力接口未公开，这里自行声明后动态获取
void applyAcrylic(HWND window) {
  // Win11 22H2+：系统级亚克力背板
  DWORD backdrop = 3;  // DWMSBT_TRANSIENTWINDOW
  HRESULT backdropResult = DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop));
  int corner = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(window, 33, &corner, sizeof(corner));

  // 33 = DWMWA_WINDOW_CORNER_PREFERENCE, 34 = DWMWA_BORDER_COLOR。
  // Win11 默认会给带背板的窗口描一条浅色 1px 边框，深色页面上很像一圈白边/白阴影，
  // 这里显式关掉（DWMWA_COLOR_NONE = 0xFFFFFFFE）。
  DWORD borderNone = 0xFFFFFFFEu;
  DwmSetWindowAttribute(window, 34, &borderNone, sizeof(borderNone));

  typedef BOOL(WINAPI * SetCompositionFn)(HWND, CompositionAttribDataLocal*);
  auto setComposition = reinterpret_cast<SetCompositionFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));

  bool applied = SUCCEEDED(backdropResult);
  wchar_t diag[256];
  swprintf_s(diag, L"acrylic: backdropHr=0x%08lX setComposition=%s",
             static_cast<unsigned long>(backdropResult), setComposition ? L"yes" : L"no");
  if (g_launcher) {
    qy::appendLog(qy::joinPath(g_launcher->dataDir(), L"logs"), "webview2", qy::toUtf8(diag));
  }
  if (setComposition) {
    AccentPolicyLocal policy{};
    policy.state = 4;                           // ACCENT_ENABLE_ACRYLICBLURBEHIND
    policy.flags = 2;                           // 允许在边框区域绘制
    policy.gradientColor = 0xB0123A50;          // ABGR，略带冷色底
    CompositionAttribDataLocal data{};
    data.attribute = 19;                        // WCA_ACCENT_POLICY
    data.data = &policy;
    data.size = sizeof(policy);
    if (setComposition(window, &data)) applied = true;
  }
  g_acrylicApplied = applied;
}

/* ------------------------------------------------------------ 拖放目标 */

class FileDropTarget : public IDropTarget {
 public:
  FileDropTarget(HWND window) : window_(window) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropTarget)) {
      *ppv = static_cast<IDropTarget*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }

  ULONG STDMETHODCALLTYPE Release() override {
    ULONG count = InterlockedDecrement(&ref_);
    if (count == 0) delete this;
    return count;
  }

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL point,
                                      DWORD* effect) override {
    (void)data;
    (void)keys;
    (void)point;
    if (effect) *effect = DROPEFFECT_COPY;
    if (g_webView) g_webView->pushDragState("enter");
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL point, DWORD* effect) override {
    (void)keys;
    (void)point;
    if (effect) *effect = DROPEFFECT_COPY;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragLeave() override {
    if (g_webView) g_webView->pushDragState("leave");
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) override {
    (void)keys;
    (void)point;
    if (effect) *effect = DROPEFFECT_COPY;

    std::vector<std::wstring> paths;
    if (data) {
      FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
      STGMEDIUM medium{};
      if (SUCCEEDED(data->GetData(&format, &medium)) && medium.hGlobal) {
        HDROP drop = static_cast<HDROP>(GlobalLock(medium.hGlobal));
        if (drop) {
          UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
          for (UINT i = 0; i < count; ++i) {
            UINT length = DragQueryFileW(drop, i, nullptr, 0);
            if (length == 0) continue;
            std::wstring path(static_cast<size_t>(length) + 1, L'\0');
            DragQueryFileW(drop, i, path.data(), length + 1);
            path.resize(length);
            paths.push_back(path);
          }
          GlobalUnlock(medium.hGlobal);
        }
        ReleaseStgMedium(&medium);
      }
    }

    if (g_webView) {
      g_webView->pushDragState("leave");
      g_webView->pushDropPaths(paths);
    }
    return S_OK;
  }

 private:
  HWND window_;
  LONG ref_ = 1;
};

std::shared_ptr<FileDropTarget> g_dropTarget;

/* -------------------------------------------------------------- 窗口图标 */

HICON loadAppIcon() {
  std::wstring candidates[2] = {qy::joinPath(qy::joinPath(g_launcher->appRoot(), L"build"), L"icon.ico"),
                                qy::joinPath(qy::exeDir(), L"icon.ico")};
  for (const auto& path : candidates) {
    if (!qy::fileExists(path)) continue;
    HICON icon = static_cast<HICON>(
        LoadImageW(nullptr, path.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
    if (icon) return icon;
  }
  return LoadIconW(nullptr, IDI_APPLICATION);
}

void refreshIcons() {
  if (g_trayIcon) {
    DestroyIcon(g_trayIcon);
    g_trayIcon = nullptr;
  }
  g_trayIcon = loadAppIcon();
  if (g_window) {
    SendMessageW(g_window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_trayIcon));
    SendMessageW(g_window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_trayIcon));
  }
  if (g_trayAdded && g_trayWindow) {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = g_trayWindow;
    data.uID = TRAY_UID;
    data.uFlags = NIF_ICON;
    data.hIcon = g_trayIcon;
    Shell_NotifyIconW(NIM_MODIFY, &data);
  }
}

/* ---------------------------------------------------------------- 托盘 */

void addTrayIcon() {
  g_trayWindow = g_window;
  g_trayIcon = loadAppIcon();

  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_trayWindow;
  data.uID = TRAY_UID;
  data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  data.uCallbackMessage = WM_APP_TRAY;
  data.hIcon = g_trayIcon;
  wcsncpy(data.szTip, L"清砚 · 桌面启动器", ARRAYSIZE(data.szTip) - 1);
  data.szTip[ARRAYSIZE(data.szTip) - 1] = L'\0';
  g_trayAdded = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
}

void removeTrayIcon() {
  if (!g_trayAdded) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_trayWindow;
  data.uID = TRAY_UID;
  Shell_NotifyIconW(NIM_DELETE, &data);
  g_trayAdded = false;
}

void showTrayMenu() {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示清砚");
  AppendMenuW(menu, MF_STRING, ID_TRAY_DATA, L"打开数据目录");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"退出清砚");

  POINT cursor{};
  GetCursorPos(&cursor);
  SetForegroundWindow(g_window);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, cursor.x, cursor.y, 0,
                 g_window, nullptr);
  DestroyMenu(menu);
}

/* ------------------------------------------------------------ 窗口行为 */

void pushWindowState() {
  if (!g_webView || !g_window) return;
  g_webView->pushWindowState(IsZoomed(g_window) != FALSE, GetForegroundWindow() == g_window);
}

void showMainWindow() {
  if (!g_window) return;
  bool wasHidden = !IsWindowVisible(g_window);
  if (IsIconic(g_window)) ShowWindow(g_window, SW_RESTORE);
  ShowWindow(g_window, SW_SHOWNORMAL);
  SetForegroundWindow(g_window);
  if (g_webView) g_webView->focusWebView();

  // 亚克力窗口隐藏再显示时 DWM 需要一次 1 像素抖动才会重新合成
  if (wasHidden) {
    RECT bounds{};
    GetWindowRect(g_window, &bounds);
    SetWindowPos(g_window, nullptr, bounds.left + 1, bounds.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(g_window, nullptr, bounds.left, bounds.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
}

void quitApp() {
  g_quitting = true;
  removeTrayIcon();
  if (g_window) DestroyWindow(g_window);
}

LRESULT CALLBACK webViewChildProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR, DWORD_PTR) {
  if (message == WM_NCHITTEST && g_window) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (!IsZoomed(g_window)) {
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
  if (!g_webView) return;
  static std::set<HWND> visited;

  g_webviewChild = g_webView->childWindow();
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

  if (visited.empty()) {
    qy::appendLog(qy::joinPath(g_launcher->dataDir(), L"logs"), "webview2",
                  "webview child window not found, border resize may be limited");
  }
}

/* --------------------------------------------------------------- 请求分发 */

void handleRequest(long long id, const std::string& method, const qy::Json& args) {
  // 窗口类指令必须留在 UI 线程
  if (method == "window:minimize") {
    ShowWindow(g_window, SW_MINIMIZE);
    if (g_webView) g_webView->postReply(id, qy::Json(true));
    return;
  }
  if (method == "window:toggle-maximize") {
    ShowWindow(g_window, IsZoomed(g_window) ? SW_RESTORE : SW_MAXIMIZE);
    if (g_webView) g_webView->postReply(id, qy::Json(true));
    return;
  }
  if (method == "window:close") {
    if (g_webView) g_webView->postReply(id, qy::Json(true));
    ShowWindow(g_window, SW_HIDE);
    return;
  }
  if (method == "window:drag") {
    if (g_webView) g_webView->postReply(id, qy::Json(true));
    ReleaseCapture();
    SendMessageW(g_window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return;
  }

  HWND window = g_window;
  qy::Launcher* launcher = g_launcher.get();
  std::thread([window, launcher, id, method, args]() {
    qy::Json result = launcher->dispatch(method, args);
    qy::Json message = qy::Json::object();
    message.set("id", static_cast<double>(id));
    message.set("ok", true);
    message.set("result", result);
    std::string text = message.dump(0);
    PostMessageW(window, WM_APP_REPLY, 0, reinterpret_cast<LPARAM>(new std::string(text)));
  }).detach();
}

/* ---------------------------------------------------------------- 窗口过程 */

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_NCCALCSIZE: {
      if (wParam == FALSE) break;
      if (IsZoomed(window)) {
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
      if (g_acrylicApplied) return 1;
      RECT rect{};
      GetClientRect(window, &rect);
      HBRUSH brush = CreateSolidBrush(RGB(0x14, 0x15, 0x1C));
      FillRect(reinterpret_cast<HDC>(wParam), &rect, brush);
      DeleteObject(brush);
      return 1;
    }

    case WM_SIZE: {
      if (g_webView) g_webView->setBounds(LOWORD(lParam), HIWORD(lParam));
      if (g_window) pushWindowState();
      return 0;
    }

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
      // 滚轮投递给键盘焦点窗口。焦点跑到框架窗口（拖过标题栏、点过边框、
      // 从托盘唤起等）时，框架自己不处理滚轮，页面就“滚不动”。这里统一转发给
      // WebView2 子窗口。注意 WM_MOUSEWHEEL 的 lParam 是屏幕坐标，原样透传即可。
      if (g_webView) {
        HWND child = g_webView->childWindow();
        if (child) {
          SendMessageW(child, message, wParam, lParam);
          return 0;
        }
      }
      break;
    }

    case WM_ACTIVATE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
      if (message == WM_SETFOCUS && g_webView && IsWindowVisible(window)) {
        g_webView->focusWebView();
      }
      pushWindowState();
      break;

    case WM_CLOSE:
      if (g_quitting) break;
      ShowWindow(window, SW_HIDE);
      return 0;

    case WM_APP_SHOW:
      showMainWindow();
      return 0;

    case WM_APP_REPLY: {
      auto* text = reinterpret_cast<std::string*>(lParam);
      if (text) {
        if (g_webView) g_webView->postJson(*text);
        delete text;
      }
      return 0;
    }

    case WM_APP_ICON_CHANGED:
      refreshIcons();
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
        case ID_TRAY_DATA: {
          std::wstring error;
          qy::shellOpen(g_launcher->dataDir(), &error);
          return 0;
        }
        case ID_TRAY_QUIT:
          quitApp();
          return 0;
        default:
          break;
      }
      break;

    case WM_DESTROY:
      if (g_dropTarget) RevokeDragDrop(window);
      removeTrayIcon();
      PostQuitMessage(0);
      return 0;

    default:
      break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

/* -------------------------------------------------------------- 创建窗口 */

HWND createMainWindow(HINSTANCE instance, const std::wstring& title) {
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = nullptr;
  windowClass.lpszClassName = qy::kWindowClass;
  RegisterClassExW(&windowClass);

  UINT dpi = GetDpiForSystem();
  int width = MulDiv(1280, dpi, 96);
  int height = MulDiv(812, dpi, 96);

  RECT workArea{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  int x = workArea.left + (workArea.right - workArea.left - width) / 2;
  int y = workArea.top + (workArea.bottom - workArea.top - height) / 2;

  HWND window = CreateWindowExW(0, qy::kWindowClass, title.c_str(),
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                    WS_CLIPCHILDREN,
                                x, y, width, height, nullptr, nullptr, instance, nullptr);
  if (!window) return nullptr;

  applyAcrylic(window);
  if (g_trayIcon) {
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_trayIcon));
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_trayIcon));
  }
  return window;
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

  g_singleMutex = CreateMutexW(nullptr, TRUE, L"Global\\QingYanLauncher.Mutex");
  if (g_singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    if (HWND existing = FindWindowW(qy::kWindowClass, nullptr)) {
      PostMessageW(existing, WM_APP_SHOW, 0, 0);
    }
    return 0;
  }

  g_launcher = std::make_unique<qy::Launcher>();
  qy::appendLog(qy::joinPath(g_launcher->dataDir(), L"logs"), "launcher",
                "start, appRoot=" + qy::toUtf8(g_launcher->appRoot()));
  // 与 Electron 版保持一致：仅在首次（seedVersion < 2）注册内置条目
  qy::Settings settings = g_launcher->readSettings();
  if (settings.seedVersion < 2) {
    g_launcher->seedApps();
    settings = g_launcher->readSettings();
    settings.seedVersion = 2;
    g_launcher->saveSettings(settings);
  }
  // 内存清理已改为原生 C++ 版，老 python 条目需就地迁移（不受首次种子限制）
  g_launcher->ensureMemCleanApp();
  // 连点器同样已原生化：bin\Clicker.exe 存在时把老 python 条目迁移过去
  g_launcher->ensureNativeApp();
  // 监控器同样是原生版：老 powershell 条目就地迁移（旧目录里的重名条目一并清掉）
  g_launcher->ensureMonitorApp();
  // 外部工具：补齐新增 exe，并清掉指向旧目录的同名重复条目
  g_launcher->ensureExternApps();

  g_window = createMainWindow(instance, L"清砚");
  if (!g_window) return 1;
  g_launcher->setOwnerWindow(g_window);

  ShowWindow(g_window, SW_SHOWNORMAL);
  UpdateWindow(g_window);

  addTrayIcon();

  g_webView = std::make_unique<qy::WebViewHost>();
  g_webView->setRequestHandler(handleRequest);
  std::wstring error;
  std::wstring cacheDir = qy::joinPath(g_launcher->dataDir(), L"WebView2");
  if (!g_webView->start(g_window, g_launcher->rendererDir(), cacheDir, &error)) {
    MessageBoxW(g_window, error.empty() ? L"WebView2 初始化失败" : error.c_str(), L"清砚", MB_ICONERROR);
  }

  RECT client{};
  GetClientRect(g_window, &client);
  g_webView->setBounds(client.right - client.left, client.bottom - client.top);

  g_dropTarget = std::make_shared<FileDropTarget>(g_window);
  g_dropTarget->AddRef();
  if (FAILED(RegisterDragDrop(g_window, g_dropTarget.get()))) {
    qy::appendLog(qy::joinPath(g_launcher->dataDir(), L"logs"), "launcher",
                  "RegisterDragDrop failed");
  }

  g_launcher->setIconChangedCallback([]() { PostMessageW(g_window, WM_APP_ICON_CHANGED, 0, 0); });

  // WebView2 子窗口要等控制器创建完成后才存在，延迟挂接边框命中测试
  std::thread([]() {
    for (int i = 0; i < 60; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (g_webView && g_webView->childWindow()) break;
    }
    PostMessageW(g_window, WM_APP_ATTACH_CHILD, 0, 0);
  }).detach();

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  if (g_webView) g_webView->stop();
  g_webView.reset();
  g_launcher.reset();
  if (g_appIcon) DestroyIcon(g_appIcon);
  if (g_trayIcon) DestroyIcon(g_trayIcon);
  if (g_singleMutex) CloseHandle(g_singleMutex);
  OleUninitialize();
  return 0;
}
