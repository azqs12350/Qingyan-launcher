#include "webview_host.h"

#include <WebView2.h>

#include <cstdio>

#include "memclean.h"
#include "util.h"

// SDK 头与会话内 COM 实现的兼容性告警，明确忽略
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"

namespace mc {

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
  EnvironmentHandler(WebViewHost* host, std::weak_ptr<int> alive) : host_(host), alive_(std::move(alive)) {}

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
    if (alive_.expired()) return S_OK;  // 宿主已销毁，放弃回调
    if (FAILED(result) || !environment) {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "create environment failed hr=0x%08lX",
                    static_cast<unsigned long>(result));
      qy::appendLog(gPaths.logsDir, "webview2", buffer);
      return S_OK;
    }
    host_->onEnvironment(environment);
    return S_OK;
  }

 private:
  WebViewHost* host_;
  std::weak_ptr<int> alive_;
  LONG ref_ = 1;
};

class ControllerHandler : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
 public:
  ControllerHandler(WebViewHost* host, std::weak_ptr<int> alive) : host_(host), alive_(std::move(alive)) {}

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
    if (alive_.expired()) return S_OK;  // 宿主已销毁，放弃回调
    if (FAILED(result) || !controller) {
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "create controller failed hr=0x%08lX",
                    static_cast<unsigned long>(result));
      qy::appendLog(gPaths.logsDir, "webview2", buffer);
      return S_OK;
    }
    host_->onController(controller);
    return S_OK;
  }

 private:
  WebViewHost* host_;
  std::weak_ptr<int> alive_;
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
      std::snprintf(buffer, sizeof(buffer), "navigation failed status=%d", static_cast<int>(status));
      qy::appendLog(gPaths.logsDir, "webview2", buffer);
    }
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

// TrySuspend 的完成回调：只记录结果，挂起状态以 get_IsSuspended 为准
class TrySuspendHandler : public ICoreWebView2TrySuspendCompletedHandler {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ICoreWebView2TrySuspendCompletedHandler)) {
      *ppv = static_cast<ICoreWebView2TrySuspendCompletedHandler*>(this);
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

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT errorCode, BOOL isSuccessful) override {
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "suspend hr=0x%08lX ok=%d",
                  static_cast<unsigned long>(errorCode), isSuccessful ? 1 : 0);
    qy::appendLog(gPaths.logsDir, "webview2", buffer);
    Release();
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

}  // namespace

WebViewHost::~WebViewHost() {
  stop();
  alive_.reset();  // 令牌过期：之后任何晚到的异步回调都不会再碰 this
}

void WebViewHost::logFailure(const char* stage, HRESULT hr) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "%s hr=0x%08lX", stage,
                static_cast<unsigned long>(hr));
  qy::appendLog(gPaths.logsDir, "webview2", buffer);
}

bool WebViewHost::start(HWND window, const std::wstring& pageDir,
                        const std::wstring& userDataDir, const std::wstring& bootScript,
                        std::wstring* error) {
  window_ = window;
  pageDir_ = pageDir;

  CreateEnvironmentFn create = createEnvironmentFunction();
  if (!create) {
    if (error) *error = L"未找到 WebView2Loader.dll（应与 MemClean.exe 同目录）";
    return false;
  }

  qy::ensureDir(userDataDir);
  ICoreWebView2EnvironmentOptions* options = nullptr;
  // 回调对象初始引用计数为 1：交给 API（内部会 AddRef）后立刻 Release 掉自己那份，避免泄漏
  auto* handler = new EnvironmentHandler(this, alive_);
  HRESULT hr = create(L"", userDataDir.c_str(), options, handler);
  handler->Release();
  if (FAILED(hr)) {
    logFailure("CreateCoreWebView2EnvironmentWithOptions", hr);
    if (error) *error = L"WebView2 环境创建失败";
    return false;
  }

  // boot 脚本要在 bridge.js 之前执行，bridge 从 window.__mcBoot 读首帧需要的初始值
  bootScript_ = bootScript;
  return true;
}

bool WebViewHost::onEnvironment(ICoreWebView2Environment* environment) {
  environment->AddRef();
  environment_ = environment;
  auto* handler = new ControllerHandler(this, alive_);
  HRESULT hr = environment->CreateCoreWebView2Controller(window_, handler);
  handler->Release();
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

  // 透明背景，让 CSS 的玻璃层透出系统材质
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
    // 发布版不开调试器：否则按 F12 就能直接向宿主发指令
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
    qy::appendLog(gPaths.logsDir, "webview2", "corewebview2_3 unavailable, virtual host skipped");
  }

  if (!bootScript_.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(bootScript_.c_str(), nullptr);
  }

  std::string bridgeScript = qy::readTextFile(qy::joinPath(pageDir_, L"bridge.js"));
  if (!bridgeScript.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(qy::toWide(bridgeScript).c_str(), nullptr);
  } else {
    qy::appendLog(gPaths.logsDir, "webview2", "bridge.js missing, renderer has no api");
  }

  // 事件处理器：add_* 会自己 AddRef，这里交出去后释放自己那份；关闭时按 token 移除
  auto* messageHandler = new MessageHandler(this);
  EventRegistrationToken messageToken{};
  if (SUCCEEDED(webview_->add_WebMessageReceived(messageHandler, &messageToken))) {
    messageTokenValue_ = static_cast<long long>(messageToken.value);
    messageHandlerAttached_ = true;
  }
  messageHandler->Release();

  auto* navigationHandler = new NavigationHandler();
  EventRegistrationToken navigationToken{};
  if (SUCCEEDED(webview_->add_NavigationCompleted(navigationHandler, &navigationToken))) {
    navigationTokenValue_ = static_cast<long long>(navigationToken.value);
    navigationHandlerAttached_ = true;
  }
  navigationHandler->Release();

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

  // 重建控制器时窗口已经是现有尺寸，先按当前客户区摆好，避免首帧尺寸为 0
  RECT client{};
  GetClientRect(window_, &client);
  controller->put_Bounds(client);
  return true;
}

void WebViewHost::detachEventHandlers() {
  if (!webview_) return;
  if (messageHandlerAttached_) {
    EventRegistrationToken token{};
    token.value = messageTokenValue_;
    webview_->remove_WebMessageReceived(token);
    messageHandlerAttached_ = false;
    messageTokenValue_ = 0;
  }
  if (navigationHandlerAttached_) {
    EventRegistrationToken token{};
    token.value = navigationTokenValue_;
    webview_->remove_NavigationCompleted(token);
    navigationHandlerAttached_ = false;
    navigationTokenValue_ = 0;
  }
}

void WebViewHost::closeView() {
  if (webview_) {
    detachEventHandlers();
    webview_->Stop();
    webview_->Release();
    webview_ = nullptr;
  }
  if (controller_) {
    controller_->Close();
    controller_->Release();
    controller_ = nullptr;
  }
  childWindow_ = nullptr;
  suspended_ = false;
  qy::appendLog(gPaths.logsDir, "webview2", "webview closed for idle");
}

bool WebViewHost::reopen(HWND window, std::wstring* error) {
  if (!environment_) {
    if (error) *error = L"WebView2 环境不可用";
    return false;
  }
  if (controller_ || webview_) return true;

  window_ = window;
  auto* handler = new ControllerHandler(this, alive_);
  HRESULT hr = environment_->CreateCoreWebView2Controller(window_, handler);
  handler->Release();
  if (FAILED(hr)) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "reopen controller failed hr=0x%08lX",
                  static_cast<unsigned long>(hr));
    qy::appendLog(gPaths.logsDir, "webview2", buffer);
    if (error) *error = L"重建 WebView2 失败";
    return false;
  }
  qy::appendLog(gPaths.logsDir, "webview2", "webview reopen requested");
  return true;
}

void WebViewHost::stop() {
  if (webview_) {
    detachEventHandlers();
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

void WebViewHost::setSuspended(bool suspended) {
  if (suspendUnsupported_ || !controller_ || !webview_) return;
  if (suspended == suspended_) return;

  ICoreWebView2Controller2* controller2 = nullptr;
  ICoreWebView2_3* webview3 = nullptr;
  auto releaseAll = [&]() {
    if (webview3) webview3->Release();
    if (controller2) controller2->Release();
  };

  if (FAILED(controller_->QueryInterface(IID_ICoreWebView2Controller2,
                                         reinterpret_cast<void**>(&controller2))) ||
      !controller2) {
    suspendUnsupported_ = true;
    releaseAll();
    qy::appendLog(gPaths.logsDir, "webview2", "controller2 unavailable, suspend disabled");
    return;
  }
  if (FAILED(webview_->QueryInterface(IID_ICoreWebView2_3,
                                      reinterpret_cast<void**>(&webview3))) ||
      !webview3) {
    suspendUnsupported_ = true;
    releaseAll();
    qy::appendLog(gPaths.logsDir, "webview2", "corewebview2_3 unavailable, suspend disabled");
    return;
  }

  if (suspended) {
    // TrySuspend 只对不可见的 WebView 生效，先隐藏再挂起
    controller2->put_IsVisible(FALSE);
    TrySuspendHandler* handler = new TrySuspendHandler();
    HRESULT hr = webview3->TrySuspend(handler);
    if (SUCCEEDED(hr)) {
      suspended_ = true;
    } else {
      handler->Release();
      char buffer[128];
      std::snprintf(buffer, sizeof(buffer), "TrySuspend failed hr=0x%08lX",
                    static_cast<unsigned long>(hr));
      qy::appendLog(gPaths.logsDir, "webview2", buffer);
      controller2->put_IsVisible(TRUE);
    }
  } else {
    if (suspended_) {
      webview3->Resume();
      suspended_ = false;
      qy::appendLog(gPaths.logsDir, "webview2", "webview resumed");
    }
    controller2->put_IsVisible(TRUE);
  }

  releaseAll();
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
    qy::appendLog(gPaths.logsDir, "webview2", "malformed message from renderer");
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

}  // namespace mc
