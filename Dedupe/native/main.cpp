// 重复检测原生版：Win32 无边框窗口 + 系统材质，界面是 HTML/CSS/JS，检测逻辑全在 C++。
#include <windows.h>
#include <windowsx.h>

#include <dwmapi.h>
#include <ole2.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"

#include "dedupe.h"
#include "util.h"
#include "webview_host.h"

namespace dd {
const wchar_t* const kAppName = L"重复检测";
const wchar_t* const kWindowClass = L"DedupeNativeWindow";
const wchar_t* const kPageHost = L"app.dedupe.local";
const wchar_t* const kFileHost = L"file.dedupe.local";
}  // namespace dd

namespace {

const UINT WM_APP_REPLY = WM_APP + 1;
const UINT WM_APP_PROGRESS = WM_APP + 2;
const UINT WM_APP_ATTACH_CHILD = WM_APP + 3;
const UINT WM_APP_SHOW = WM_APP + 4;
const UINT WM_APP_EVENT = WM_APP + 5;  // 后台线程 → UI 线程转发事件（事件名 + JSON）

struct PostedEvent {
  std::string name;
  std::string json;
};

const int kMinWidth = 1000;
const int kMinHeight = 600;
const int kDefaultWidth = 1200;
const int kDefaultHeight = 800;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HWND g_webviewChild = nullptr;
HANDLE g_singleMutex = nullptr;
bool g_quitting = false;
bool g_accentApplied = false;
bool g_maximized = false;
COLORREF g_fallbackBg = RGB(0x14, 0x16, 0x1C);

// 窗口是否处于最大化：直接查系统状态，避免自己维护标志漏同步
bool windowMaximized() { return g_window != nullptr && IsZoomed(g_window) != FALSE; }

std::unique_ptr<dd::ConfigStore> g_config;
std::unique_ptr<dd::Engine> g_engine;
std::unique_ptr<dd::WebViewHost> g_view;

std::atomic<bool> g_scanning{false};
std::atomic<bool> g_cancelScan{false};
std::thread g_scanThread;
std::atomic<bool> g_childAttached{false};  // WebView2 子窗口已挂上子类化
std::atomic<int> g_activeWorkers{0};       // 正在执行的删除/信息查询工作线程数（退出前要等它们收尾）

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
  // 界面是深色，系统材质必须走深色主题，否则浅色 Mica 会把半透明面板冲成灰白
  DWORD dark = 1;
  if (FAILED(DwmSetWindowAttribute(window, 20, &dark, sizeof(dark)))) {
    DwmSetWindowAttribute(window, 19, &dark, sizeof(dark));
  }

  int corner = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(window, 33, &corner, sizeof(corner));

  DWORD borderNone = 0xFFFFFFFEu;
  DwmSetWindowAttribute(window, 34, &borderNone, sizeof(borderNone));

  // 把 DWM 玻璃框延伸满整个窗口：否则云母只在 WS_THICKFRAME 的 6~8px 边框带里绘制，
  // 窗口四周会多出一圈灰蒙蒙的粗边，圆角也接不上（星页/内存清理同款修复）。
  MARGINS glassFrame = {-1, -1, -1, -1};
  DwmExtendFrameIntoClientArea(window, &glassFrame);

  HRESULT result = E_FAIL;
  if (systemBuild() >= 22000) {
    int backdrop = 2;  // DWMSBT_MAINWINDOW
    result = DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop));
  }

  typedef BOOL(WINAPI * SetCompositionFn)(HWND, CompositionAttribDataLocal*);
  auto setComposition = reinterpret_cast<SetCompositionFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
  bool accent = false;
  if (setComposition && FAILED(result)) {
    AccentPolicyLocal policy{};
    policy.state = 4;                   // ACCENT_ENABLE_ACRYLICBLURBEHIND
    policy.flags = 2;
    policy.gradientColor = 0xB01A1C21;
    CompositionAttribDataLocal data{};
    data.attribute = 19;                // WCA_ACCENT_POLICY
    data.data = &policy;
    data.size = sizeof(policy);
    accent = setComposition(window, &data) != FALSE;
  }
  g_accentApplied = SUCCEEDED(result) || accent;
}

/* ---------------------------------------------------------------- 窗口 */

std::wstring formatGeometry(HWND window) {
  RECT rect{};
  if (IsZoomed(window)) {
    // 最大化时存还原后的尺寸：否则下次启动会变成一个占满屏幕的普通窗口
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (GetWindowPlacement(window, &placement)) {
      rect = placement.rcNormalPosition;
    } else {
      GetWindowRect(window, &rect);
    }
  } else {
    GetWindowRect(window, &rect);
  }
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%dx%d+%d+%d", static_cast<int>(rect.right - rect.left),
                static_cast<int>(rect.bottom - rect.top), static_cast<int>(rect.left),
                static_cast<int>(rect.top));
  return qy::toWide(buffer);
}

bool parseGeometry(const std::wstring& text, RECT* rect) {
  if (text.empty()) return false;
  int width = 0;
  int height = 0;
  int x = 0;
  int y = 0;
  if (swscanf(text.c_str(), L"%dx%d+%d+%d", &width, &height, &x, &y) != 4) return false;
  if (width < kMinWidth || height < kMinHeight) return false;
  rect->left = x;
  rect->top = y;
  rect->right = x + width;
  rect->bottom = y + height;
  return true;
}

/* ------------------------------------------------------------ 文件夹选择 */

bool pickFolders(const std::wstring& initial, bool multi, std::vector<std::wstring>* out) {
  IFileOpenDialog* dialog = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog));
  if (FAILED(hr) || !dialog) return false;

  bool ok = false;
  do {
    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    if (multi) options |= FOS_ALLOWMULTISELECT;
    dialog->SetOptions(options);
    dialog->SetTitle(L"选择要扫描的文件夹");

    if (!initial.empty() && qy::dirExists(initial)) {
      IShellItem* folder = nullptr;
      if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_IShellItem,
                                                reinterpret_cast<void**>(&folder))) &&
          folder) {
        dialog->SetFolder(folder);
        folder->Release();
      }
    }

    if (dialog->Show(g_window) != S_OK) break;

    IShellItemArray* items = nullptr;
    if (FAILED(dialog->GetResults(&items)) || !items) break;
    DWORD count = 0;
    items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
      IShellItem* item = nullptr;
      if (FAILED(items->GetItemAt(i, &item)) || !item) continue;
      LPWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        out->push_back(std::wstring(path));
        CoTaskMemFree(path);
      }
      item->Release();
    }
    items->Release();
    ok = !out->empty();
  } while (false);

  dialog->Release();
  return ok;
}

bool pickSaveTarget(std::wstring* out) {
  IFileSaveDialog* dialog = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IFileSaveDialog, reinterpret_cast<void**>(&dialog));
  if (FAILED(hr) || !dialog) return false;

  bool ok = false;
  do {
    dialog->SetTitle(L"保存日志");
    dialog->SetDefaultExtension(L"txt");
    const COMDLG_FILTERSPEC filters[] = {{L"文本文件", L"*.txt"}, {L"所有文件", L"*.*"}};
    dialog->SetFileTypes(2, filters);
    dialog->SetFileName(L"重复检测日志.txt");
    if (dialog->Show(g_window) != S_OK) break;

    IShellItem* item = nullptr;
    if (FAILED(dialog->GetResult(&item)) || !item) break;
    LPWSTR path = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
      *out = std::wstring(path);
      CoTaskMemFree(path);
      ok = true;
    }
    item->Release();
  } while (false);

  dialog->Release();
  return ok;
}

/* --------------------------------------------------------------- 请求分发 */

void postResult(long long id, const qy::Json& result) {
  if (g_view) g_view->postReply(id, result);
}

// 任何线程都可以调用：WebView2 对象只能在 UI 线程访问，所以统一 PostMessage 回来再转发
void postEventToUi(HWND window, const std::string& name, const qy::Json& payload) {
  PostedEvent* event = new PostedEvent{name, payload.dump(0)};
  if (!PostMessageW(window, WM_APP_EVENT, 0, reinterpret_cast<LPARAM>(event))) delete event;
}

qy::Json messageResult(long long id, const qy::Json& result) {
  qy::Json message = qy::Json::object();
  message.set("id", static_cast<double>(id));
  message.set("ok", true);
  message.set("result", result);
  return message;
}

void runInWorker(HWND window, long long id, std::function<qy::Json()> task) {
  g_activeWorkers.fetch_add(1);
  std::thread([window, id, task]() {
    // 删除走 IFileOperation（回收站）需要这个线程有 COM 环境
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    qy::Json result;
    try {
      result = task();
    } catch (...) {
      result = qy::Json::object();
      result.set("ok", false);
      result.set("message", "内部错误");
    }
    std::string text = messageResult(id, result).dump(0);
    PostMessageW(window, WM_APP_REPLY, 0, reinterpret_cast<LPARAM>(new std::string(text)));
    CoUninitialize();
    g_activeWorkers.fetch_sub(1);
  }).detach();
}

void startScan(HWND window, long long id, const qy::Json& args) {
  if (g_scanning.exchange(true)) {
    if (g_view) g_view->postError(id, "正在扫描中，请稍候");
    return;
  }
  if (g_scanThread.joinable()) g_scanThread.join();
  g_cancelScan = false;

  {
    qy::Json state = qy::Json::object();
    state.set("scanning", true);
    postEventToUi(window, "scan:state", state);
  }

  g_scanThread = std::thread([window, id, args]() {
    dd::Engine* engine = g_engine.get();
    // 进度回调会被多个工作线程同时调用，节流时间戳必须是原子的
    auto lastPost = std::make_shared<std::atomic<long long>>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());

    auto progress = [window, lastPost](const dd::ScanProgress& state) {
      long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
      bool forced = state.value >= 1.0;
      long long previous = lastPost->load(std::memory_order_relaxed);
      if (!forced && now - previous < 70) return;
      lastPost->store(now, std::memory_order_relaxed);
      qy::Json payload = qy::Json::object();
      payload.set("value", state.value);
      payload.set("message", state.message);
      std::string text = payload.dump(0);
      PostMessageW(window, WM_APP_PROGRESS, 0, reinterpret_cast<LPARAM>(new std::string(text)));
    };

    qy::Json result;
    if (engine) {
      result = engine->scan(args, progress, &g_cancelScan);
    } else {
      result = qy::Json::object();
      result.set("ok", false);
      result.set("message", "引擎未初始化");
    }
    g_scanning = false;

    {
      qy::Json state = qy::Json::object();
      state.set("scanning", false);
      postEventToUi(window, "scan:state", state);
    }

    std::string text = messageResult(id, result).dump(0);
    PostMessageW(window, WM_APP_REPLY, 0, reinterpret_cast<LPARAM>(new std::string(text)));
  });
}

void handleRequest(long long id, const std::string& method, const qy::Json& args) {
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
  if (method == "win:drag") {
    postResult(id, qy::Json(true));
    ReleaseCapture();
    SendMessageW(g_window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return;
  }
  if (method == "win:toggle-maximize") {
    if (windowMaximized()) {
      ShowWindow(g_window, SW_RESTORE);
    } else {
      ShowWindow(g_window, SW_MAXIMIZE);
    }
    g_maximized = windowMaximized();
    postResult(id, qy::Json(g_maximized));
    return;
  }
  if (method == "win:is-maximized") {
    g_maximized = windowMaximized();
    postResult(id, qy::Json(g_maximized));
    return;
  }
  if (method == "config:get") {
    postResult(id, g_config->snapshot());
    return;
  }
  if (method == "config:save") {
    g_config->applyPatch(args);
    postResult(id, qy::Json(true));
    return;
  }
  if (method == "folder:pick") {
    std::vector<std::wstring> paths;
    bool multi = args.boolAt("multi", false);
    std::wstring initial = qy::toWide(args.strAt("initial"));
    bool picked = pickFolders(initial, multi, &paths);
    qy::Json result = qy::Json::object();
    result.set("ok", picked);
    qy::Json list = qy::Json::array();
    for (const auto& path : paths) list.push(qy::toUtf8(path));
    result.set("paths", list);
    postResult(id, result);
    return;
  }
  if (method == "log:read") {
    postResult(id, g_engine->logRead());
    return;
  }
  if (method == "log:clear") {
    postResult(id, g_engine->logClear());
    return;
  }
  if (method == "log:save") {
    std::wstring target;
    if (!pickSaveTarget(&target)) {
      qy::Json result = qy::Json::object();
      result.set("ok", false);
      result.set("cancel", true);
      postResult(id, result);
      return;
    }
    postResult(id, g_engine->logSave(target));
    return;
  }
  if (method == "open:file" || method == "open:folder") {
    std::wstring path = qy::toWide(args.strAt("path"));
    std::wstring error;
    bool ok = qy::shellOpen(path, &error);
    qy::Json result = qy::Json::object();
    result.set("ok", ok);
    if (!ok) result.set("message", qy::toUtf8(error));
    postResult(id, result);
    return;
  }
  if (method == "open:reveal") {
    std::wstring path = qy::toWide(args.strAt("path"));
    bool ok = qy::shellReveal(path);
    qy::Json result = qy::Json::object();
    result.set("ok", ok);
    postResult(id, result);
    return;
  }
  if (method == "scan:start") {
    startScan(g_window, id, args);
    return;
  }
  if (method == "scan:cancel") {
    g_cancelScan = true;
    postResult(id, qy::Json(true));
    return;
  }
  if (method == "app:quit") {
    postResult(id, qy::Json(true));
    PostMessageW(g_window, WM_CLOSE, 0, 0);
    return;
  }
  if (method == "delete:paths" || method == "delete:plan") {
    std::vector<std::wstring> paths;
    if (const qy::Json* list = args.find("paths"); list && list->isArray()) {
      for (const qy::Json& item : list->items()) {
        if (item.isString() && !item.str().empty()) paths.push_back(qy::toWide(item.str()));
      }
    }
    // 只认这两种 kind，防止前端传错值让目录当文件删 / 文件当目录删
    std::wstring kind = args.strAt("kind", "file") == "folder" ? L"folder" : L"file";
    dd::Engine* engine = g_engine.get();
    if (method == "delete:plan") {
      runInWorker(g_window, id, [engine, paths, kind]() { return engine->deletePlan(paths, kind); });
    } else {
      runInWorker(g_window, id, [engine, paths, kind]() { return engine->deletePaths(paths, kind); });
    }
    return;
  }
  if (method == "file:info") {
    std::wstring path = qy::toWide(args.strAt("path"));
    dd::Engine* engine = g_engine.get();
    runInWorker(g_window, id, [engine, path]() { return engine->fileInfo(path); });
    return;
  }

  if (g_view) g_view->postError(id, "未知指令：" + method);
}

/* ---------------------------------------------------------------- 窗口过程 */

LRESULT CALLBACK webViewChildProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR, DWORD_PTR) {
  if (message == WM_NCHITTEST && g_window) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (!windowMaximized()) {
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
  if (g_webviewChild) g_childAttached = true;
  EnumChildWindows(
      g_window,
      [](HWND child, LPARAM) -> BOOL {
        if (visited.insert(child).second) SetWindowSubclass(child, webViewChildProc, 1, 0);
        return TRUE;
      },
      0);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_NCCALCSIZE: {
      // 两种调用都必须返回 0：wParam == FALSE 时若交给 DefWindowProc，
      // 它会按 WS_THICKFRAME 留一圈约 7px 的非客户区，DWM 随即在外围画经典边框、内容内缩。
      if (wParam != FALSE && windowMaximized()) {
        // 最大化时要扣掉边框厚度，否则窗口会盖住任务栏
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

    case WM_SIZE:
      g_maximized = windowMaximized();
      if (g_view) g_view->setBounds(LOWORD(lParam), HIWORD(lParam));
      return 0;

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
      if (g_view) {
        HWND child = g_view->childWindow();
        if (child) {
          SendMessageW(child, message, wParam, lParam);
          return 0;
        }
      }
      break;

    case WM_SETFOCUS:
      if (g_view && IsWindowVisible(window)) g_view->focusWebView();
      break;

    case WM_CLOSE:
      if (!g_quitting) {
        g_quitting = true;
        if (g_config) g_config->setGeometry(formatGeometry(window));
        g_cancelScan = true;
        if (g_scanThread.joinable()) g_scanThread.join();
        // 删除/预检工作在独立线程里跑：等它们收尾再销毁窗口，避免进程半途退出留下
        // 删了一半的批次和没落盘的日志。等待期间把标题改成提示，最多等 3 分钟；
        // 前端在删除进行中也会挡住关闭按钮（app.js 的 S.deleting），这里是兜底
        if (g_activeWorkers.load() > 0) SetWindowTextW(window, L"正在完成删除，请稍候…");
        for (int waited = 0; g_activeWorkers.load() > 0 && waited < 180000; waited += 20) {
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (g_view) g_view->stop();
        g_view.reset();
        DestroyWindow(window);
        return 0;
      }
      break;

    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;

    case WM_APP_SHOW:
      ShowWindow(window, SW_SHOWNORMAL);
      SetForegroundWindow(window);
      return 0;

    case WM_APP_REPLY: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (text && g_view) g_view->postJson(*text);
      return 0;
    }

    case WM_APP_PROGRESS: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (text && g_view) {
        bool ok = false;
        qy::Json payload = qy::Json::parse(*text, &ok);
        if (ok) g_view->postEvent("scan:progress", payload);
      }
      return 0;
    }

    case WM_APP_EVENT: {
      std::unique_ptr<PostedEvent> event(reinterpret_cast<PostedEvent*>(lParam));
      if (event && g_view) {
        bool ok = false;
        qy::Json payload = qy::Json::parse(event->json, &ok);
        if (ok) g_view->postEvent(event->name, payload);
      }
      return 0;
    }

    case WM_APP_ATTACH_CHILD:
      attachChildSubclass();
      return 0;

    default:
      break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

HWND createMainWindow(HINSTANCE instance) {
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = nullptr;
  windowClass.lpszClassName = dd::kWindowClass;
  RegisterClassExW(&windowClass);

  UINT dpi = GetDpiForSystem();
  int width = MulDiv(kDefaultWidth, dpi, 96);
  int height = MulDiv(kDefaultHeight, dpi, 96);

  RECT workArea{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  int x = workArea.left + (workArea.right - workArea.left - width) / 2;
  int y = workArea.top + (workArea.bottom - workArea.top - height) / 2;

  RECT saved{};
  if (parseGeometry(g_config->current().geometry, &saved)) {
    width = saved.right - saved.left;
    height = saved.bottom - saved.top;
    x = saved.left;
    y = saved.top;
    // 越界时拉回可视区域，避免换显示器后窗口跑到屏幕外
    if (x + width > workArea.right) x = workArea.right - width;
    if (y + height > workArea.bottom) y = workArea.bottom - height;
    if (x < workArea.left) x = workArea.left;
    if (y < workArea.top) y = workArea.top;
  }

  HWND window = CreateWindowExW(0, dd::kWindowClass, dd::kAppName,
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                    WS_CLIPCHILDREN,
                                x, y, width, height, nullptr, nullptr, instance, nullptr);
  if (!window) return nullptr;

  applyBackdrop(window);
  HINSTANCE module = GetModuleHandleW(nullptr);
  HICON icon = static_cast<HICON>(LoadIconW(module, MAKEINTRESOURCEW(1)));
  if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);
  if (icon) SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
  // 小图标单独按 16px 取，别让系统把 32px 硬缩，任务栏/Alt+Tab 更清楚
  HICON smallIcon = static_cast<HICON>(
      LoadImageW(module, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
  if (smallIcon) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
  return window;
}

std::wstring resolveAppRoot() {
  std::wstring dir = qy::exeDir();
  std::wstring leaf = qy::fileName(dir);
  for (auto& c : leaf) c = static_cast<wchar_t>(towlower(c));
  if (leaf == L"bin") return qy::parentDir(dir);
  return dir;
}

std::string buildBootScript() {
  qy::Json boot = g_config->snapshot();
  return "window.__ddBoot=" + boot.dump(0) + ";";
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  g_instance = instance;

  typedef BOOL(WINAPI * SetDpiAwarenessFn)(HANDLE);
  if (auto setDpi = reinterpret_cast<SetDpiAwarenessFn>(
          GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
    setDpi(reinterpret_cast<HANDLE>(-4));
  } else {
    SetProcessDPIAware();
  }

  if (FAILED(OleInitialize(nullptr))) return 1;

  g_singleMutex = CreateMutexW(nullptr, TRUE, L"Global\\Dedupe.Native.Mutex");
  if (g_singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    if (HWND existing = FindWindowW(dd::kWindowClass, nullptr)) {
      PostMessageW(existing, WM_APP_SHOW, 0, 0);
    }
    return 0;
  }

  std::wstring appRoot = resolveAppRoot();
  g_config = std::make_unique<dd::ConfigStore>(appRoot);
  g_config->load();
  g_engine = std::make_unique<dd::Engine>(appRoot, g_config.get());

  g_window = createMainWindow(instance);
  if (!g_window) return 1;

  ShowWindow(g_window, SW_SHOWNORMAL);
  UpdateWindow(g_window);

  g_view = std::make_unique<dd::WebViewHost>();
  g_view->setRequestHandler(handleRequest);
  std::wstring cacheDir = qy::joinPath(appRoot, L"WebView2");
  std::wstring error;
  if (!g_view->start(g_window, qy::joinPath(appRoot, L"src"), cacheDir,
                     qy::toWide(buildBootScript()), &error)) {
    MessageBoxW(g_window, error.empty() ? L"WebView2 初始化失败" : error.c_str(), dd::kAppName,
                MB_ICONERROR);
  }

  RECT client{};
  GetClientRect(g_window, &client);
  g_view->setBounds(client.right - client.left, client.bottom - client.top);

  // WebView2 子窗口是异步创建的：定时把 attach 消息投递给 UI 线程自己检查，工作线程不碰 g_view
  std::thread([]() {
    for (int i = 0; i < 60 && !g_childAttached.load(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (g_childAttached.load() || !IsWindow(g_window)) break;
      PostMessageW(g_window, WM_APP_ATTACH_CHILD, 0, 0);
    }
  }).detach();

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  if (g_scanThread.joinable()) g_scanThread.join();
  if (g_view) g_view->stop();
  g_view.reset();
  // 删除是在 runInWorker 的独立线程里做的，退出时它可能还在写日志/删文件，
  // 这里故意不释放 Engine（进程结束由系统回收），避免释放后仍被访问
  g_engine.release();
  g_config.release();
  if (g_singleMutex) CloseHandle(g_singleMutex);
  OleUninitialize();
  return 0;
}
