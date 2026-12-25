#include "webview_host.h"

#include <WebView2.h>
#include <shlwapi.h>
#include <shellapi.h>

#include <cstdio>
#include <vector>

#include "starpage.h"
#include "util.h"

// SDK 头与会话内 COM 实现的兼容性告警，明确忽略
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"

namespace sp {

namespace {

typedef HRESULT(STDAPICALLTYPE* CreateEnvironmentFn)(
    PCWSTR browserExecutableFolder, PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler);

CreateEnvironmentFn createEnvironmentFunction() {
  static CreateEnvironmentFn function = nullptr;
  if (function) return function;

  HMODULE module = LoadLibraryW(qy::joinPath(qy::exeDir(), L"WebView2Loader.dll").c_str());
  if (!module) {
    // 单文件 exe：dll 内嵌在资源里，启动时已解压出来
    std::wstring packed = embeddedLoaderPath();
    if (!packed.empty()) module = LoadLibraryW(packed.c_str());
  }
  if (!module) module = LoadLibraryW(L"WebView2Loader.dll");
  if (!module) return nullptr;

  function = reinterpret_cast<CreateEnvironmentFn>(
      GetProcAddress(module, "CreateCoreWebView2EnvironmentWithOptions"));
  return function;
}

std::string mimeOfFile(const std::wstring& name) {
  std::string lower = qy::toUtf8(name);
  for (auto& c : lower) c = static_cast<char>(::tolower(c));
  auto ends = [&lower](const char* suffix) {
    size_t length = strlen(suffix);
    return lower.size() >= length && lower.compare(lower.size() - length, length, suffix) == 0;
  };
  if (ends(".png")) return "image/png";
  if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
  if (ends(".gif")) return "image/gif";
  if (ends(".webp")) return "image/webp";
  if (ends(".bmp")) return "image/bmp";
  if (ends(".svg")) return "image/svg+xml";
  return "application/octet-stream";
}

class EnvironmentHandler : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
 public:
  explicit EnvironmentHandler(WebViewHost* host) : host_(host) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)) {
      *ppv = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result,
                                   ICoreWebView2Environment* environment) override {
    if (!host_ || !host_->isAlive()) return S_OK;
    if (FAILED(result) || !environment) {
      host_->onEnvironmentFailed(static_cast<long long>(result));
      return S_OK;
    }
    host_->onEnvironment(environment);
    return S_OK;
  }

 private:
  WebViewHost* host_;
  LONG ref_ = 1;
};

class ControllerHandler : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
 public:
  explicit ControllerHandler(WebViewHost* host) : host_(host) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)) {
      *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
    if (!host_ || !host_->isAlive()) return S_OK;
    if (FAILED(result) || !controller) {
      host_->onControllerFailed(static_cast<long long>(result));
      return S_OK;
    }
    host_->onController(controller);
    return S_OK;
  }

 private:
  WebViewHost* host_;
  LONG ref_ = 1;
};

// 只认本应用页面发来的消息：WebView 一旦被导航到其它站点（拖入文件、脚本跳转、
// 未来新增的链接行为），外部页面也能往宿主发消息，这条校验是 API 的边界。
bool isAppPageSource(const std::wstring& source) {
  return source.rfind(std::wstring(L"https://").append(kPageHost).append(L"/"), 0) == 0;
}

void openExternal(const std::wstring& url) {
  if (url.empty()) return;
  if (url.rfind(L"http://", 0) != 0 && url.rfind(L"https://", 0) != 0 &&
      url.rfind(L"mailto:", 0) != 0) {
    return;  // 只放行常见外链协议，避免 file: / javascript: 之类被拉起来
  }
  ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

class MessageHandler : public ICoreWebView2WebMessageReceivedEventHandler {
 public:
  explicit MessageHandler(WebViewHost* host) : host_(host) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2WebMessageReceivedEventHandler)) {
      *ppv = static_cast<ICoreWebView2WebMessageReceivedEventHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2WebMessageReceivedEventArgs* args) override {
    (void)sender;
    if (!args || !host_ || !host_->isAlive()) return S_OK;

    // 消息来源必须是应用自己的页面；读不到来源（老运行时）时放行，别把功能整死
    LPWSTR source = nullptr;
    if (SUCCEEDED(args->get_Source(&source)) && source) {
      std::wstring sourceText(source);
      CoTaskMemFree(source);
      if (!isAppPageSource(sourceText)) {
        host_->logLine("dropped message from " + qy::toUtf8(sourceText));
        return S_OK;
      }
    }

    // postMessage 传字符串时 get_WebMessageAsJson 会返回带引号的 JSON 字面量，
    // 因此优先按字符串读取，拿不到再退回 JSON。
    LPWSTR text = nullptr;
    if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text) {
      host_->onWebMessage(qy::toUtf8(text));
      CoTaskMemFree(text);
      return S_OK;
    }

    LPWSTR payload = nullptr;
    if (SUCCEEDED(args->get_WebMessageAsJson(&payload)) && payload) {
      host_->onWebMessage(qy::toUtf8(payload));
      CoTaskMemFree(payload);
    }
    return S_OK;
  }

 private:
  WebViewHost* host_;
  LONG ref_ = 1;
};

class NavigationHandler : public ICoreWebView2NavigationCompletedEventHandler {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2NavigationCompletedEventHandler)) {
      *ppv = static_cast<ICoreWebView2NavigationCompletedEventHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2NavigationCompletedEventArgs* args) override {
    (void)sender;
    BOOL success = FALSE;
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
    if (args) {
      args->get_IsSuccess(&success);
      args->get_WebErrorStatus(&status);
    }
    if (!success) {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "navigation failed status=%d",
                    static_cast<int>(status));
      qy::appendLog(qy::exeDir(), "webview2", buffer);
    }
    (void)ref_;  // 统计字段仅用于调试
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

/** 页面里的外链一律用系统浏览器打开，绝不让 WebView 自己导航走：
    主界面被替换后就再也回不来，而且外部页面会继承注入的 bridge.js。 */
class NavigationStartingHandler : public ICoreWebView2NavigationStartingEventHandler {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2NavigationStartingEventHandler)) {
      *ppv = static_cast<ICoreWebView2NavigationStartingEventHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2NavigationStartingEventArgs* args) override {
    (void)sender;
    if (!args) return S_OK;
    LPWSTR uri = nullptr;
    if (FAILED(args->get_Uri(&uri)) || !uri) return S_OK;
    std::wstring target(uri);
    CoTaskMemFree(uri);
    if (isAppPageSource(target)) return S_OK;

    args->put_Cancel(TRUE);
    openExternal(target);
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

/** target="_blank" 的链接：交给系统浏览器，不在应用里开新窗 */
class NewWindowHandler : public ICoreWebView2NewWindowRequestedEventHandler {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2NewWindowRequestedEventHandler)) {
      *ppv = static_cast<ICoreWebView2NewWindowRequestedEventHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2NewWindowRequestedEventArgs* args) override {
    (void)sender;
    if (!args) return S_OK;
    LPWSTR uri = nullptr;
    if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
      openExternal(std::wstring(uri));
      CoTaskMemFree(uri);
    }
    args->put_Handled(TRUE);
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

class ProcessFailedHandler : public ICoreWebView2ProcessFailedEventHandler {
 public:
  explicit ProcessFailedHandler(WebViewHost* host) : host_(host) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2ProcessFailedEventHandler)) {
      *ppv = static_cast<ICoreWebView2ProcessFailedEventHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2ProcessFailedEventArgs* args) override {
    (void)sender;
    if (!host_ || !host_->isAlive()) return S_OK;
    COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_UNKNOWN_PROCESS_EXITED;
    if (args) args->get_ProcessFailedKind(&kind);
    host_->onProcessFailed(static_cast<int>(kind));
    return S_OK;
  }

 private:
  WebViewHost* host_;
  LONG ref_ = 1;
};

// 附件图片：由宿主直接把磁盘文件流回页面，避免 https 页面加载 file:// 被 Chromium 拦掉
class AttachResourceHandler : public ICoreWebView2WebResourceRequestedEventHandler {
 public:
  explicit AttachResourceHandler(WebViewHost* host) : host_(host) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2WebResourceRequestedEventHandler)) {
      *ppv = static_cast<ICoreWebView2WebResourceRequestedEventHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2WebResourceRequestedEventArgs* args) override {
    (void)sender;
    if (!args || !host_ || !host_->isAlive()) return S_OK;
    ICoreWebView2WebResourceRequest* request = nullptr;
    LPWSTR uri = nullptr;
    if (FAILED(args->get_Request(&request)) || !request) return S_OK;
    request->get_Uri(&uri);
    if (!uri) {
      request->Release();
      return S_OK;
    }
    void* response = nullptr;
    bool ok = host_->createAttachResponse(std::wstring(uri), &response);
    CoTaskMemFree(uri);
    request->Release();
    if (ok && response) {
      args->put_Response(static_cast<ICoreWebView2WebResourceResponse*>(response));
      static_cast<ICoreWebView2WebResourceResponse*>(response)->Release();
    }
    return S_OK;
  }

 private:
  WebViewHost* host_;
  LONG ref_ = 1;
};

}  // namespace

WebViewHost::~WebViewHost() { stop(); }

void WebViewHost::logLine(const std::string& text) {
  std::wstring dir;
  {
    std::lock_guard<std::mutex> lock(logMutex_);
    dir = logDir_;
  }
  qy::appendLog(dir.empty() ? qy::exeDir() : dir, "webview2", text);
}

void WebViewHost::logFailure(const char* stage, HRESULT hr) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "%s hr=0x%08lX", stage, static_cast<unsigned long>(hr));
  logLine(buffer);
}

bool WebViewHost::start(HWND window, const std::wstring& pageDir,
                        const std::wstring& userDataDir, const std::wstring& bootScript,
                        std::wstring* error) {
  window_ = window;
  pageDir_ = pageDir;
  userDataDir_ = userDataDir;
  if (!bootScript.empty()) bootScript_ = bootScript;

  CreateEnvironmentFn create = createEnvironmentFunction();
  if (!create) {
    if (error) *error = L"未找到 WebView2Loader.dll（应与 StarPage.exe 同目录）";
    return false;
  }

  qy::ensureDir(userDataDir);
  alive_.store(true);
  ICoreWebView2EnvironmentOptions* options = nullptr;
  HRESULT hr = create(L"", userDataDir.c_str(), options, new EnvironmentHandler(this));
  if (FAILED(hr)) {
    alive_.store(false);
    logFailure("CreateCoreWebView2EnvironmentWithOptions", hr);
    if (error) *error = L"WebView2 环境创建失败";
    return false;
  }
  return true;
}

void WebViewHost::onEnvironmentFailed(long long hr) {
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer), "create environment failed hr=0x%08llX",
                static_cast<unsigned long long>(hr));
  logLine(buffer);
  if (window_ && IsWindowVisible(window_)) {
    MessageBoxW(window_,
                L"无法启动内置浏览器组件（WebView2）。\n请确认系统已安装 Microsoft Edge WebView2 运行库后重试，"
                L"或查看日志目录 logs\\webview2.log。",
                L"星页", MB_ICONERROR | MB_OK);
  }
}

void WebViewHost::onControllerFailed(long long hr) {
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer), "create controller failed hr=0x%08llX",
                static_cast<unsigned long long>(hr));
  logLine(buffer);
  // 控制器建不起来界面就是白的：节流后请求 main 重建一次整个 WebView
  if (!alive_.load()) return;
  ULONGLONG now = GetTickCount64();
  if (now - lastRestartTick_ < 5000) return;
  lastRestartTick_ = now;
  if (window_ && IsWindow(window_)) PostMessageW(window_, WM_APP + 8, 0, 0);
}

bool WebViewHost::onEnvironment(ICoreWebView2Environment* environment) {
  if (!alive_.load() || !environment) return false;
  environment->AddRef();
  environment_ = environment;
  HRESULT hr = environment->CreateCoreWebView2Controller(window_, new ControllerHandler(this));
  if (FAILED(hr)) logFailure("CreateCoreWebView2Controller", hr);
  return SUCCEEDED(hr);
}

bool WebViewHost::onController(ICoreWebView2Controller* controller) {
  if (!alive_.load() || !controller) return false;
  controller->AddRef();
  controller_ = controller;
  bool ok = attachWebView(controller);
  if (!ok) logFailure("attachWebView", E_FAIL);
  return ok;
}

bool WebViewHost::attachWebView(ICoreWebView2Controller* controller) {
  HRESULT hr = controller->get_CoreWebView2(&webview_);
  if (FAILED(hr) || !webview_) return false;

  RECT bounds{};
  GetClientRect(window_, &bounds);
  controller->put_Bounds(bounds);
  controller->put_IsVisible(TRUE);

  // 透明背景 + 系统材质，让 CSS 的半透明玻璃层透出桌面
  ICoreWebView2Controller2* controller2 = nullptr;
  if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller2,
                                           reinterpret_cast<void**>(&controller2))) &&
      controller2) {
    COREWEBVIEW2_COLOR color = {0, 0, 0, 0};
    controller2->put_DefaultBackgroundColor(color);
    controller2->Release();
  }

  ICoreWebView2Settings* settings = nullptr;
  if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
    settings->put_IsScriptEnabled(TRUE);
    settings->put_IsWebMessageEnabled(TRUE);
    settings->put_AreDefaultScriptDialogsEnabled(TRUE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_AreDevToolsEnabled(FALSE);  // 发布版关闭 F12，调试时临时改 TRUE
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_AreHostObjectsAllowed(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    settings->put_IsBuiltInErrorPageEnabled(TRUE);
    settings->Release();
  }

  // 本地目录映射成 https 源，相对路径与 CSP 'self' 都能正常工作
  ICoreWebView2_3* webview3 = nullptr;
  if (SUCCEEDED(webview_->QueryInterface(IID_ICoreWebView2_3,
                                         reinterpret_cast<void**>(&webview3))) &&
      webview3) {
    HRESULT mapHr = webview3->SetVirtualHostNameToFolderMapping(
        kPageHost, pageDir_.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
    if (FAILED(mapHr)) logFailure("SetVirtualHostNameToFolderMapping", mapHr);
    webview3->Release();
  } else {
    logLine("corewebview2_3 unavailable, virtual host skipped");
  }

  // 附件图片走宿主资源处理器
  webview_->AddWebResourceRequestedFilter(
      std::wstring(L"https://").append(kAttachHost).append(L"/*").c_str(),
      COREWEBVIEW2_WEB_RESOURCE_CONTEXT_IMAGE);
  resourceToken_ = {};
  webview_->add_WebResourceRequested(new AttachResourceHandler(this), &resourceToken_);

  // 引导脚本与桥接脚本每次加载页面（含重建 WebView）都要重新注入
  if (!bootScript_.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(bootScript_.c_str(), nullptr);
  }

  std::string bridgeScript = qy::readTextFile(qy::joinPath(pageDir_, L"bridge.js"));
  if (!bridgeScript.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(qy::toWide(bridgeScript).c_str(), nullptr);
  } else {
    logLine("bridge.js missing, renderer has no api");
  }

  messageToken_ = {};
  webview_->add_WebMessageReceived(new MessageHandler(this), &messageToken_);

  navStartToken_ = {};
  webview_->add_NavigationStarting(new NavigationStartingHandler(), &navStartToken_);

  newWindowToken_ = {};
  webview_->add_NewWindowRequested(new NewWindowHandler(), &newWindowToken_);

  navigationToken_ = {};
  webview_->add_NavigationCompleted(new NavigationHandler(), &navigationToken_);

  // 渲染进程崩溃 / 被系统杀掉后自动重载；浏览器进程整体退出由 main 重建 WebView
  failedToken_ = {};
  webview_->add_ProcessFailed(new ProcessFailedHandler(this), &failedToken_);

  webview_->Navigate(std::wstring(L"https://").append(kPageHost).append(L"/index.html").c_str());

  // 找到 WebView 的子窗口，供边框命中测试使用
  childWindow_ = nullptr;
  EnumChildWindows(
      window_,
      [](HWND child, LPARAM param) -> BOOL {
        wchar_t className[128] = {0};
        GetClassNameW(child, className, 127);
        if (wcsstr(className, L"Chrome_WidgetWin") || wcsstr(className, L"WebView")) {
          *reinterpret_cast<HWND*>(param) = child;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&childWindow_));
  return true;
}

void WebViewHost::detachAndRelease() {
  alive_.store(false);  // 之后的异步回调一律忽略
  if (webview_) {
    // 先摘掉事件处理器，WebView2 就不会再回调到 this
    if (resourceToken_.value) webview_->remove_WebResourceRequested(resourceToken_);
    if (messageToken_.value) webview_->remove_WebMessageReceived(messageToken_);
    if (navStartToken_.value) webview_->remove_NavigationStarting(navStartToken_);
    if (newWindowToken_.value) webview_->remove_NewWindowRequested(newWindowToken_);
    if (navigationToken_.value) webview_->remove_NavigationCompleted(navigationToken_);
    if (failedToken_.value) webview_->remove_ProcessFailed(failedToken_);
    resourceToken_ = {};
    messageToken_ = {};
    navStartToken_ = {};
    newWindowToken_ = {};
    navigationToken_ = {};
    failedToken_ = {};
    webview_->Stop();
    webview_->Release();
    webview_ = nullptr;
  }
  if (controller_) {
    controller_->Close();
    controller_->Release();
    controller_ = nullptr;
  }
  if (environment_) {
    environment_->Release();
    environment_ = nullptr;
  }
  childWindow_ = nullptr;
}

void WebViewHost::stop() { detachAndRelease(); }

void WebViewHost::restart() {
  logLine("restart webview");
  detachAndRelease();
  std::wstring err;
  if (!start(window_, pageDir_, userDataDir_, bootScript_, &err)) {
    logLine("restart failed");
  }
}

void WebViewHost::setBounds(int width, int height) {
  if (!controller_) return;
  RECT bounds{0, 0, width, height};
  controller_->put_Bounds(bounds);
}

void WebViewHost::onProcessFailed(int kind) {
  if (!alive_.load()) return;
  ULONGLONG now = GetTickCount64();
  if (now - lastRestartTick_ < 5000) {
    logLine("process failed again within 5s, throttled");
    return;
  }
  lastRestartTick_ = now;
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer), "process failed kind=%d", kind);
  logLine(buffer);

  // 渲染进程 / 子框架进程挂了：页面还能用，直接重载即可
  if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED ||
      kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE ||
      kind == COREWEBVIEW2_PROCESS_FAILED_KIND_FRAME_RENDER_PROCESS_EXITED) {
    if (webview_) webview_->Reload();
    return;
  }
  // 浏览器 / GPU / 工具进程退出：WebView 客户端本身已不可用，Reload 无效，
  // 交给 main 线程整只重建（WebView2 回调线程里不能直接销毁自身）
  if (window_ && IsWindow(window_)) PostMessageW(window_, WM_APP + 8, 0, 0);
}

void WebViewHost::postJson(const std::string& json) {
  if (!webview_) return;
  webview_->PostWebMessageAsJson(qy::toWide(json).c_str());
}

void WebViewHost::postReply(long long id, const qy::Json& result) {
  qy::Json message = qy::Json::object();
  message.set("id", static_cast<double>(id));
  message.set("ok", true);
  message.set("result", result);
  postJson(message.dump(0));
}

void WebViewHost::postError(long long id, const std::string& text) {
  qy::Json message = qy::Json::object();
  message.set("id", static_cast<double>(id));
  message.set("ok", false);
  message.set("error", text);
  postJson(message.dump(0));
}

void WebViewHost::postEvent(const std::string& eventName, const qy::Json& payload) {
  qy::Json message = payload.isObject() ? payload : qy::Json::object();
  message.set("event", eventName);
  postJson(message.dump(0));
}

void WebViewHost::focusWebView() {
  if (!controller_) return;
  controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

void WebViewHost::setAttachDir(const std::wstring& dir) {
  std::lock_guard<std::mutex> lock(attachMutex_);
  attachDir_ = dir;
}

std::wstring WebViewHost::attachDir() const {
  std::lock_guard<std::mutex> lock(attachMutex_);
  return attachDir_;
}

bool WebViewHost::createAttachResponse(const std::wstring& uri, void** response) {
  if (!environment_ || !response) return false;

  size_t slash = uri.find_last_of(L'/');
  std::wstring name = slash == std::wstring::npos ? std::wstring() : uri.substr(slash + 1);
  size_t query = name.find_first_of(L"?#");
  if (query != std::wstring::npos) name.resize(query);

  std::wstring dir;
  {
    std::lock_guard<std::mutex> lock(attachMutex_);
    dir = attachDir_;
  }

  // 只允许附件目录内的安全文件名：页面里的图片地址来自笔记正文，
  // 不校验就可能被编码过的 ../ 之类读到目录外的文件
  std::wstring path;
  if (!name.empty() && isSafeAttachName(qy::toUtf8(name))) {
    path = qy::joinPath(dir, name);
  }
  if (path.empty() || !qy::fileExists(path)) {
    ICoreWebView2WebResourceResponse* empty = nullptr;
    environment_->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", &empty);
    *response = empty;
    return empty != nullptr;
  }

  IStream* stream = nullptr;
  if (!SUCCEEDED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0,
                                        FALSE, nullptr, &stream)) ||
      !stream) {
    return false;
  }

  std::string mime = mimeOfFile(path);
  std::wstring headers = L"Content-Type: " + qy::toWide(mime) + L"\r\nCache-Control: max-age=60";
  ICoreWebView2WebResourceResponse* created = nullptr;
  environment_->CreateWebResourceResponse(stream, 200, L"OK", headers.c_str(), &created);
  stream->Release();
  *response = created;
  return created != nullptr;
}

void WebViewHost::onWebMessage(const std::string& payload) {
  bool ok = false;
  qy::Json message = qy::Json::parse(payload, &ok);
  if (!ok || !message.isObject()) {
    logLine("malformed message from renderer");
    return;
  }

  double rawId = message.numAt("id", -1.0);
  std::string method = message.strAt("method");
  if (rawId < 0 || method.empty()) return;

  const qy::Json* args = message.find("args");
  if (requestHandler_) {
    requestHandler_(static_cast<long long>(rawId), method, args ? *args : qy::Json());
  }
}

}  // namespace sp
