#include <windows.h>
#include <windowsx.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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

// 任务栏身份。Win11 拿不到显式 AUMID 时会退回 exe 资源图标，
// 有了它任务栏按钮才会跟着窗口图标（WM_SETICON）走
const wchar_t* const kAppUserModelId = L"QingYan.Desktop.Launcher";

const int kMinWidth = 1024;
const int kMinHeight = 660;
// 窗口圆角半径，必须与 renderer/styles.css 里的 --radius-window 一致。
// 取值只能是系统(DWM)圆角那个量级(8px)——见 applyAcrylic 里的说明。
const int kCornerRadius = 8;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HWND g_webviewChild = nullptr;
HWND g_trayWindow = nullptr;
HANDLE g_singleMutex = nullptr;
HICON g_windowIconBig = nullptr;    // 256px，任务栏/Alt-Tab 用
HICON g_windowIconSmall = nullptr;  // 32px，标题栏与托盘用
bool g_windowIconsOwned = false;    // 退回到系统默认图标时不能 DestroyIcon
// 换下来的旧图标不能马上 DestroyIcon：任务栏按钮、Alt-Tab 列表可能还握着那个句柄，
// 提前释放会渲染成空白或花屏。统一挂起来，退出时再释放，一次切换多占几百 KB 无所谓。
std::vector<HICON> g_retiredIcons;
bool g_quitting = false;
bool g_trayAdded = false;
bool g_acrylicApplied = false;

std::unique_ptr<qy::Launcher> g_launcher;
std::unique_ptr<qy::WebViewHost> g_webView;

// 请求队列：所有碰条目数据的 IPC 都排到单个工作线程上，天然串行，不需要每请求一个线程。
// 长任务（内存清理）另起一条线程，避免把列表/启动一起堵住。
struct Job {
  long long id;
  std::string method;
  qy::Json args;
};

std::deque<Job> g_jobs;
std::mutex g_jobMutex;
std::condition_variable g_jobCv;
std::thread g_worker;
bool g_workerStop = false;
std::atomic<bool> g_memCleanRunning{false};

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

  // 深色模式：背板换成深色材质，边缘万一还差一像素也是深色，不会像浅色材质那样发白
  BOOL darkMode = TRUE;
  DwmSetWindowAttribute(window, 20, &darkMode, sizeof(darkMode));

  // 33 = DWMWA_WINDOW_CORNER_PREFERENCE, 34 = DWMWA_BORDER_COLOR。
  // Win11 默认会给带背板的窗口描一条浅色 1px 边框，深色页面上很像一圈白边/白阴影，
  // 这里显式关掉（DWMWA_COLOR_NONE = 0xFFFFFFFE）。
  DWORD borderNone = 0xFFFFFFFEu;
  DwmSetWindowAttribute(window, 34, &borderNone, sizeof(borderNone));

  // 【不要再加 SetWindowCompositionAttribute 的 ACCENT_ENABLE_ACRYLICBLURBEHIND】
  // 实测（2026-12-08）那条老亚克力会把 gradientColor 的底色铺满整个窗口矩形，
  // 既不受 DWM 圆角裁剪、也不受 SetWindowRgn 裁剪，结果就是 CSS 圆角外侧露出一圈
  // 卡其色的月牙边（浅色背景下看着就是白边）。系统背板(DWMWA_SYSTEMBACKDROP_TYPE)
  // 才是被正确裁剪的那一层，模糊效果由它提供即可，颜色交给 CSS。
  //
  // 但系统背板只按 DWM 自己的圆角(约 8px)裁，同样不理 SetWindowRgn。所以 CSS 圆角
  // 一旦大于 8px（原来是 18px），两个圆角之间就会夹出一条露出背板的月牙——浅色
  // 材质时就是用户看到的“白边”。既然剪不掉，就把三者对齐：DWM 圆角、窗口区域、
  // CSS --radius-window 全部用 8px，中间没有缝隙，任何背景色下都不会再有异色弧。
  typedef BOOL(WINAPI * SetCompositionFn)(HWND, CompositionAttribDataLocal*);
  auto setComposition = reinterpret_cast<SetCompositionFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));

  bool applied = SUCCEEDED(backdropResult);
  wchar_t diag[256];
  swprintf_s(diag, L"acrylic: backdropHr=0x%08lX setComposition=%s (accent disabled by design)",
             static_cast<unsigned long>(backdropResult), setComposition ? L"yes" : L"no");
  if (g_launcher) {
    qy::appendLog(qy::joinPath(g_launcher->dataDir(), L"logs"), "webview2", qy::toUtf8(diag));
  }
  g_acrylicApplied = applied;
}

// 系统亚克力 / DWM 背板是铺满整个窗口矩形的，而网页那层只画 CSS 圆角以内的区域，
// 圆角外侧那四小块三角区在网页里是透明的，于是直接露出亚克力底色——在浅色桌面或
// 白色窗口前面就表现为四个角各有一道发白的月牙边。
// 用 SetWindowRgn 把窗口本身裁成和 CSS 一样的圆角，三角区不属于窗口，就什么都不画了。
void applyRoundedRegion(HWND window, int radius) {
  if (!window) return;
  if (radius <= 0) {
    SetWindowRgn(window, nullptr, TRUE);  // 最大化时还原成直角
    return;
  }
  RECT rect{};
  GetWindowRect(window, &rect);
  int width = rect.right - rect.left;
  int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return;
  // 参数是椭圆宽高，所以传 radius*2 得到的就是 radius 的圆角
  HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius * 2, radius * 2);
  if (region) SetWindowRgn(window, region, TRUE);  // 成功后 region 归系统所有，不要再 DeleteObject
}

void refreshRoundedRegion(HWND window) {
  if (!window) return;
  if (IsZoomed(window)) {
    applyRoundedRegion(window, 0);
    return;
  }
  UINT dpi = GetDpiForWindow(window);
  applyRoundedRegion(window, MulDiv(kCornerRadius, static_cast<int>(dpi), 96));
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

const int kAppIconBigSize = 256;    // WM_SETICON ICON_BIG：任务栏、Alt-Tab
const int kAppIconSmallSize = 32;  // WM_SETICON ICON_SMALL / 托盘

HICON loadIconAtSize(const std::wstring& path, int size) {
  HICON icon = static_cast<HICON>(
      LoadImageW(nullptr, path.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE));
  if (!icon) {
    // 单尺寸 ICO 或尺寸对不上时，退回系统默认尺寸，至少别没图标
    icon = static_cast<HICON>(
        LoadImageW(nullptr, path.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
  }
  return icon;
}

// 图标来源优先级：设置里选中的主图标（dataDir\icon.ico）> 源码树 build\icon.ico > exe 同目录
void loadAppIcon(HICON* big, HICON* small, bool* owned) {
  if (big) *big = nullptr;
  if (small) *small = nullptr;
  if (owned) *owned = false;

  std::vector<std::wstring> candidates;
  if (g_launcher) candidates.push_back(g_launcher->mainIconPath());
  if (g_launcher) {
    candidates.push_back(qy::joinPath(qy::joinPath(g_launcher->appRoot(), L"build"), L"icon.ico"));
  }
  candidates.push_back(qy::joinPath(qy::exeDir(), L"icon.ico"));

  for (const auto& path : candidates) {
    if (!qy::fileExists(path)) continue;
    // 大、小两个尺寸分开取，避免把 256px 硬缩成 16px 当托盘图标
    HICON bigIcon = loadIconAtSize(path, kAppIconBigSize);
    if (!bigIcon) continue;
    HICON smallIcon = loadIconAtSize(path, kAppIconSmallSize);
    if (!smallIcon) smallIcon = bigIcon;

    if (big) *big = bigIcon;
    if (small) *small = smallIcon;
    if (owned) *owned = true;
    return;
  }

  HICON fallback = LoadIconW(nullptr, IDI_APPLICATION);
  if (big) *big = fallback;
  if (small) *small = fallback;
  if (owned) *owned = false;
}

// Explorer 的任务栏按钮只在按钮创建时取一次窗口图标，之后 WM_SETICON 只改窗口自己的
// 大小图标（标题栏、Alt+Tab 立刻变），按钮不重建就一直挂着旧图标的快照。
// 托盘走 NIM_MODIFY 是直接换句柄重画，所以历来是托盘先变、任务栏不动。
// DeleteTab + AddTab 是官方给出的「重建这个窗口的任务栏项」入口。
void rebuildTaskbarButton(HWND window) {
  ITaskbarList* taskbar = nullptr;
  if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&taskbar)))) {
    return;
  }
  if (SUCCEEDED(taskbar->HrInit())) {
    taskbar->DeleteTab(window);
    taskbar->AddTab(window);
  }
  taskbar->Release();
}

void refreshIcons() {
  HICON nextBig = nullptr;
  HICON nextSmall = nullptr;
  bool owned = false;
  loadAppIcon(&nextBig, &nextSmall, &owned);

  HICON previousBig = g_windowIconBig;
  HICON previousSmall = g_windowIconSmall;
  bool previousOwned = g_windowIconsOwned;

  g_windowIconBig = nextBig;
  g_windowIconSmall = nextSmall;
  g_windowIconsOwned = owned;

  if (g_window && nextBig) {
    HICON smallIcon = nextSmall ? nextSmall : nextBig;
    SendMessageW(g_window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(nextBig));
    SendMessageW(g_window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    // 类图标也要设：Explorer 重建按钮或取值回退时会读它，留空就退回 exe 资源里
    // 编译期那份图标（app.rc 的 build\icon.ico），运行时怎么换都换不掉
    SetClassLongPtrW(g_window, GCLP_HICON, reinterpret_cast<LONG_PTR>(nextBig));
    SetClassLongPtrW(g_window, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(smallIcon));
    // 收在托盘时窗口本来就没有任务栏按钮，显示时会按当时的新图标重新建，不必重建
    if (IsWindowVisible(g_window)) rebuildTaskbarButton(g_window);
  }
  if (g_trayAdded && g_trayWindow) {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = g_trayWindow;
    data.uID = TRAY_UID;
    data.uFlags = NIF_ICON;
    data.hIcon = nextSmall ? nextSmall : nextBig;
    Shell_NotifyIconW(NIM_MODIFY, &data);
  }

  // 旧句柄先挂起，退出时统一释放（任务栏/Alt-Tab 可能还在用）
  if (previousOwned) {
    if (previousBig && previousBig != nextBig && previousBig != nextSmall) {
      g_retiredIcons.push_back(previousBig);
    }
    if (previousSmall && previousSmall != previousBig && previousSmall != nextBig &&
        previousSmall != nextSmall) {
      g_retiredIcons.push_back(previousSmall);
    }
  }
}

/* ---------------------------------------------------------------- 托盘 */

void addTrayIcon() {
  g_trayWindow = g_window;
  if (!g_windowIconBig) {
    HICON big = nullptr;
    HICON small = nullptr;
    bool owned = false;
    loadAppIcon(&big, &small, &owned);
    g_windowIconBig = big;
    g_windowIconSmall = small;
    g_windowIconsOwned = owned;
  }

  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_trayWindow;
  data.uID = TRAY_UID;
  data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  data.uCallbackMessage = WM_APP_TRAY;
  data.hIcon = g_windowIconSmall ? g_windowIconSmall : g_windowIconBig;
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
  if (message == WM_NCDESTROY) {
    // 子窗口销毁时把钩子摘掉，否则句柄被系统复用后新窗口会漏挂（四个边框就拖不动了）
    RemoveWindowSubclass(window, webViewChildProc, 1);
  }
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

  g_webviewChild = g_webView->childWindow();
  int attached = 0;
  if (g_webviewChild && SetWindowSubclass(g_webviewChild, webViewChildProc, 1, 0)) ++attached;

  // Chromium 内部还有渲染窗口，边框命中要把所有子窗口都挂上。
  // SetWindowSubclass 对同一 (hwnd, proc, id) 是幂等的：已挂过返回 FALSE，不会重复叠加，
  // 因此不必再用静态集合记录句柄（那个集合会随 WebView2 重建子窗口而失效）。
  EnumChildWindows(
      g_window,
      [](HWND child, LPARAM param) -> BOOL {
        if (SetWindowSubclass(child, webViewChildProc, 1, 0)) {
          *reinterpret_cast<int*>(param) += 1;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&attached));

  if (!attached) {
    qy::appendLogF(qy::joinPath(g_launcher->dataDir(), L"logs"), "webview2",
                   "no webview child window subclassed, border resize may be limited");
  }
}

/* --------------------------------------------------------------- 请求分发 */

void replyFromAnyThread(long long id, const qy::Json& result) {
  qy::Json message = qy::Json::object();
  message.set("id", static_cast<double>(id));
  message.set("ok", true);
  message.set("result", result);
  auto* text = new std::string(message.dump(0));
  // 窗口可能已经销毁：投递失败就把这块内存收回，不再泄漏
  if (!PostMessageW(g_window, WM_APP_REPLY, 0, reinterpret_cast<LPARAM>(text))) delete text;
}

void workerLoop() {
  // 工作线程上要用 WIC（图标缩放）和 Shell COM，这里统一初始化一次 MTA
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  while (true) {
    Job job{};
    {
      std::unique_lock<std::mutex> lock(g_jobMutex);
      g_jobCv.wait(lock, []() { return g_workerStop || !g_jobs.empty(); });
      if (g_workerStop && g_jobs.empty()) break;
      job = std::move(g_jobs.front());
      g_jobs.pop_front();
    }
    qy::Json result = g_launcher->dispatch(job.method, job.args);
    replyFromAnyThread(job.id, result);
  }
  CoUninitialize();
}

void startWorker() { g_worker = std::thread(workerLoop); }

void stopWorker() {
  {
    std::lock_guard<std::mutex> lock(g_jobMutex);
    g_workerStop = true;
  }
  g_jobCv.notify_all();
  if (g_worker.joinable()) g_worker.join();
}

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

  // 文件选择框是模态的：只能在 UI 线程上跑（跨线程 owner 会让对话框抢不到焦点），
  // 同时 Launcher 里这条分支不持锁，不会把其他 IPC 一起堵住
  if (method == "launcher:add") {
    qy::Json result = g_launcher->dispatch(method, args);
    if (g_webView) g_webView->postReply(id, result);
    return;
  }

  // 内存清理最长 120 秒：单独一条线程，同一时刻只允许一个
  if (method == "memclean:clean") {
    if (g_memCleanRunning.exchange(true)) {
      qy::Json busy = qy::Json::object();
      busy.set("ok", false);
      busy.set("message", "上一次清理还没结束");
      if (g_webView) g_webView->postReply(id, busy);
      return;
    }
    qy::Launcher* launcher = g_launcher.get();
    std::thread([launcher, id, method, args]() {
      qy::Json result = launcher->dispatch(method, args);
      g_memCleanRunning = false;
      replyFromAnyThread(id, result);
    }).detach();
    return;
  }

  // 其余全部排进单个工作线程：天然串行，不需要"每请求一个线程"
  {
    std::lock_guard<std::mutex> lock(g_jobMutex);
    g_jobs.push_back(Job{id, method, args});
  }
  g_jobCv.notify_one();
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

    case WM_DPICHANGED: {
      // 拖到不同缩放比例的显示器上时，系统给的建议矩形要照抄，
      // 否则 WebView2 的边界和最小尺寸还停在旧 DPI 上（表现为一片模糊或错位）
      const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
      if (suggested) {
        SetWindowPos(window, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }

    case WM_SIZE: {
      // 圆角裁剪跟着尺寸走：拖大拖小、最大化/还原都要重算，否则区域会停在旧尺寸
      refreshRoundedRegion(window);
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
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (text && g_webView) g_webView->postJson(*text);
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

  // WS_EX_NOREDIRECTIONBITMAP：窗口不分配 GDI 重定向表面，WebView2 的透明背景
  // 才能真正透出下面的 DWM 亚克力。缺了它，网页里透明的地方（比如 .app 的
  // 18px 圆角外侧）会被填成白色，窗口四角就出现白弧。
  HWND window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, qy::kWindowClass, title.c_str(),
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                    WS_CLIPCHILDREN,
                                x, y, width, height, nullptr, nullptr, instance, nullptr);
  if (!window) return nullptr;

  applyAcrylic(window);
  refreshRoundedRegion(window);
  HICON big = nullptr;
  HICON small = nullptr;
  bool owned = false;
  loadAppIcon(&big, &small, &owned);
  g_windowIconBig = big;
  g_windowIconSmall = small;
  g_windowIconsOwned = owned;
  if (big) {
    HICON smallIcon = small ? small : big;
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big));
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    // 类图标设上，新建的任务栏按钮和取值回退都能拿到运行时图标，而不是 exe 资源里那份
    SetClassLongPtrW(window, GCLP_HICON, reinterpret_cast<LONG_PTR>(big));
    SetClassLongPtrW(window, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(smallIcon));
  }
  return window;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  g_instance = instance;

  // 开机自启走 --tray：只驻留托盘，不弹主窗口
  bool startHidden = std::wstring(GetCommandLineW()).find(L"--tray") != std::wstring::npos;

  // 高分屏下按物理像素布局，避免 UI 被系统拉伸
  typedef BOOL(WINAPI * SetDpiAwarenessFn)(HANDLE);
  if (auto setDpi = reinterpret_cast<SetDpiAwarenessFn>(
          GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
    setDpi(reinterpret_cast<HANDLE>(-4));  // PER_MONITOR_AWARE_V2
  } else {
    SetProcessDPIAware();
  }

  if (FAILED(OleInitialize(nullptr))) return 1;

  // 显式 AppUserModelID，必须在建窗前设。不设的话 Win11 会按 exe 路径推一个隐式身份，
  // 任务栏按钮的图标直接拿 exe 资源里那张（app.rc 编进去的），窗口图标根本不参与
  SetCurrentProcessExplicitAppUserModelID(kAppUserModelId);

  // 普通用户没有 SeCreateGlobalPrivilege，Global\ 命名对象会创建失败；
  // 失败时退回会话内的 Local\ （和 MemClean 的处理保持一致），否则双击两次就是两个窗口
  g_singleMutex = CreateMutexW(nullptr, TRUE, L"Global\\QingYanLauncher.Mutex");
  if (!g_singleMutex) {
    g_singleMutex = CreateMutexW(nullptr, TRUE, L"Local\\QingYanLauncher.Mutex");
  }
  if (g_singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    // 开机自启那次不抢已有实例的窗口，避免登录时把上次留着的界面弹出来
    if (!startHidden) {
      if (HWND existing = FindWindowW(qy::kWindowClass, nullptr)) {
        PostMessageW(existing, WM_APP_SHOW, 0, 0);
      }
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
  // 历史图标是 1024px 原画（每张 1 MB 以上），超过 256 KB 的就地重压成 128px
  g_launcher->compactIcons(256 * 1024);
  // 视频下载器的 Playwright 依赖 runtime\python，缺失时只记日志（不再静默下载）
  g_launcher->warnMissingVideoRuntime();
  // 设置里选中的主图标要在建窗口前就打包成 ICO，否则首帧只能退回 exe 里的旧图标
  if (!g_launcher->syncMainIcon(g_launcher->readSettings().icon)) {
    qy::appendLog(qy::joinPath(g_launcher->logDir(), L"icon"), "icon",
                  "startup pack failed, fallback to build\\icon.ico");
  }

  g_window = createMainWindow(instance, L"清砚");
  if (!g_window) return 1;
  g_launcher->setOwnerWindow(g_window);

  if (!startHidden) {
    ShowWindow(g_window, SW_SHOWNORMAL);
    UpdateWindow(g_window);
  }

  addTrayIcon();

  g_webView = std::make_unique<qy::WebViewHost>();
  g_webView->setRequestHandler(handleRequest);
  // 图标不进 IPC：apps 目录和 assets 目录各映射一个虚拟主机，页面按 URL 取图
  g_webView->mapHost(L"icons.qingyan.local", g_launcher->appsDir());
  g_webView->mapHost(L"assets.qingyan.local", g_launcher->assetsDir());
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

  // IPC 工作线程在消息循环之前起来，避免首屏 list 请求被丢进未启动的队列
  startWorker();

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

  stopWorker();  // 先把还在跑的 IPC 收尾，再拆 WebView / Launcher
  if (g_webView) g_webView->stop();
  g_webView.reset();
  g_launcher.reset();
  if (g_windowIconsOwned) {
    if (g_windowIconBig) DestroyIcon(g_windowIconBig);
    if (g_windowIconSmall && g_windowIconSmall != g_windowIconBig) DestroyIcon(g_windowIconSmall);
  }
  for (HICON retired : g_retiredIcons) DestroyIcon(retired);
  g_retiredIcons.clear();
  g_windowIconBig = nullptr;
  g_windowIconSmall = nullptr;
  if (g_singleMutex) CloseHandle(g_singleMutex);
  OleUninitialize();
  return 0;
}
