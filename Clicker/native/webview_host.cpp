#include "webview_host.h"

#include <WebView2.h>
#include <shlwapi.h>

#include <cstdio>

#include "clicker.h"
#include "util.h"

// SDK 头与会话内 COM 实现的兼容性告警，明确忽略
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"

namespace cl {

namespace {

typedef HRESULT(STDAPICALLTYPE* CreateEnvironmentFn)(
    PCWSTR browserExecutableFolder, PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler);

CreateEnvironmentFn createEnvironmentFunction() {
  static CreateEnvironmentFn function = nullptr;
  if (function) return function;

  HMODULE module = LoadLibraryW(qy::joinPath(qy::exeDir(), L"WebView2Loader.dll").c_str());
  if (!module) module = LoadLibraryW(L"WebView2Loader.dll");
  if (!module) return nullptr;

  function = reinterpret_cast<CreateEnvironmentFn>(
      GetProcAddress(module, "CreateCoreWebView2EnvironmentWithOptions"));
  return function;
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
    if (FAILED(result) || !environment) {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "create environment failed hr=0x%08lX",
                    static_cast<unsigned long>(result));
      qy::appendLog(qy::exeDir(), "webview2", buffer);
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
    if (FAILED(result) || !controller) {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "create controller failed hr=0x%08lX",
                    static_cast<unsigned long>(result));
      qy::appendLog(qy::exeDir(), "webview2", buffer);
      return S_OK;
    }
    host_->onController(controller);
    return S_OK;
  }

 private:
  WebViewHost* host_;
  LONG ref_ = 1;
};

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
    if (!args) return S_OK;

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
  explicit NavigationHandler(WebViewHost* host) : host_(host) {}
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
    } else if (host_) {
      host_->onNavigationCompleted();
    }
    return S_OK;
  }

 private:
  WebViewHost* host_ = nullptr;
  LONG ref_ = 1;
};

/* 页面里的 window.open / target=_blank 不应该真的弹出新窗口 */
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
    if (args) {
      args->put_Handled(TRUE);
      args->put_NewWindow(nullptr);
    }
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

/* 渲染进程崩溃：界面会变成白窗，但全局钩子还活着，必须重载而不是放着 */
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
    COREWEBVIEW2_PROCESS_FAILED_KIND kind =
        COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED;
    if (args) args->get_ProcessFailedKind(&kind);
    if (host_) host_->onProcessFailed(static_cast<int>(kind));
    return S_OK;
  }

 private:
  WebViewHost* host_ = nullptr;
  LONG ref_ = 1;
};

}  // namespace

WebViewHost::~WebViewHost() { stop(); }

void WebViewHost::onNavigationCompleted() { reloadCount_ = 0; }

void WebViewHost::onProcessFailed(int kind) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "process failed kind=%d retry=%d", kind, reloadCount_);
  qy::appendLog(qy::exeDir(), "webview2", buffer);

  // 只有渲染进程能就地重载；浏览器进程退出得重建环境，这里交给上层重启
  if (kind != static_cast<int>(COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED)) return;
  if (reloadCount_ >= 3) {
    qy::appendLog(qy::exeDir(), "webview2", "render process failed 3 times, give up reload");
    return;
  }
  ++reloadCount_;
  // COM 回调里直接 Reload 会有重入风险，转回窗口线程执行
  if (window_) PostMessageW(window_, kWebViewReloadMessage, 0, 0);
}

void WebViewHost::reload() {
  if (!webview_) return;
  HRESULT hr = webview_->Reload();
  if (FAILED(hr)) logFailure("Reload", hr);
}

void WebViewHost::logFailure(const char* stage, HRESULT hr) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "%s hr=0x%08lX", stage, static_cast<unsigned long>(hr));
  qy::appendLog(qy::exeDir(), "webview2", buffer);
}

bool WebViewHost::start(HWND window, const std::wstring& pageDir,
                        const std::wstring& userDataDir, const std::wstring& bootScript,
                        std::wstring* error) {
  window_ = window;
  pageDir_ = pageDir;

  CreateEnvironmentFn create = createEnvironmentFunction();
  if (!create) {
    if (error) *error = L"未找到 WebView2Loader.dll（应与 Clicker.exe 同目录）";
    return false;
  }

  qy::ensureDir(userDataDir);
  ICoreWebView2EnvironmentOptions* options = nullptr;
  HRESULT hr = create(L"", userDataDir.c_str(), options, new EnvironmentHandler(this));
  if (FAILED(hr)) {
    logFailure("CreateCoreWebView2EnvironmentWithOptions", hr);
    if (error) *error = L"WebView2 环境创建失败";
    return false;
  }

  // boot 脚本要在 bridge.js 之前执行，bridge 从 window.__clBoot 读首帧需要的初始值
  bootScript_ = bootScript;
  return true;
}

bool WebViewHost::onEnvironment(ICoreWebView2Environment* environment) {
  environment->AddRef();
  environment_ = environment;
  HRESULT hr = environment->CreateCoreWebView2Controller(window_, new ControllerHandler(this));
  if (FAILED(hr)) logFailure("CreateCoreWebView2Controller", hr);
  return SUCCEEDED(hr);
}

bool WebViewHost::onController(ICoreWebView2Controller* controller) {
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

  // 透明背景，让页面的圆角与渐变透出窗口材质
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
    // 发布版关掉 DevTools：否则 F12 就能调 window.api 直接驱动连点
    settings->put_AreDevToolsEnabled(FALSE);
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
    qy::appendLog(qy::exeDir(), "webview2", "corewebview2_3 unavailable, virtual host skipped");
  }

  if (!bootScript_.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(bootScript_.c_str(), nullptr);
    bootScript_.clear();
  }

  std::string bridgeScript = qy::readTextFile(qy::joinPath(pageDir_, L"bridge.js"));
  if (!bridgeScript.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(qy::toWide(bridgeScript).c_str(), nullptr);
  } else {
    qy::appendLog(qy::exeDir(), "webview2", "bridge.js missing, renderer has no api");
  }

  EventRegistrationToken messageToken{};
  webview_->add_WebMessageReceived(new MessageHandler(this), &messageToken);

  EventRegistrationToken navigationToken{};
  webview_->add_NavigationCompleted(new NavigationHandler(this), &navigationToken);

  EventRegistrationToken newWindowToken{};
  webview_->add_NewWindowRequested(new NewWindowHandler(), &newWindowToken);

  EventRegistrationToken processFailedToken{};
  webview_->add_ProcessFailed(new ProcessFailedHandler(this), &processFailedToken);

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

void WebViewHost::stop() {
  if (webview_) {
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
}

void WebViewHost::setBounds(int width, int height) {
  if (!controller_) return;
  RECT bounds{0, 0, width, height};
  controller_->put_Bounds(bounds);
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

void WebViewHost::onWebMessage(const std::string& payload) {
  bool ok = false;
  qy::Json message = qy::Json::parse(payload, &ok);
  if (!ok || !message.isObject()) {
    qy::appendLog(qy::exeDir(), "webview2", "malformed message from renderer");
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

}  // namespace cl
