#include "webview_host.h"

#include <WebView2.h>

#include <cstdio>
#include <vector>

#include "util.h"

// SDK 头与会话内 COM 实现的兼容性告警，明确忽略
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"

namespace qy {

namespace {

const wchar_t* kVirtualHost = L"app.qingyan.local";
const bool kTransparentWebView = true;

typedef HRESULT(STDAPICALLTYPE* CreateEnvironmentFn)(
    PCWSTR browserExecutableFolder, PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler);

CreateEnvironmentFn createEnvironmentFunction() {
  static CreateEnvironmentFn function = nullptr;
  if (function) return function;

  HMODULE module = LoadLibraryW(joinPath(exeDir(), L"WebView2Loader.dll").c_str());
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
      appendLog(exeDir(), "webview2", buffer);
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
      appendLog(exeDir(), "webview2", buffer);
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

    // postMessage 传字符串时，get_WebMessageAsJson 会返回带引号的 JSON 字面量，
    // 因此优先按字符串读取，拿不到再退回 JSON。
    LPWSTR text = nullptr;
    if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text) {
      host_->onWebMessage(toUtf8(text));
      CoTaskMemFree(text);
      return S_OK;
    }

    LPWSTR payload = nullptr;
    if (SUCCEEDED(args->get_WebMessageAsJson(&payload)) && payload) {
      host_->onWebMessage(toUtf8(payload));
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
      appendLog(exeDir(), "webview2", buffer);
    }
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

}  // namespace

WebViewHost::~WebViewHost() { stop(); }

void WebViewHost::logFailure(const char* stage, HRESULT hr) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "%s hr=0x%08lX", stage, static_cast<unsigned long>(hr));
  appendLog(exeDir(), "webview2", buffer);
}

bool WebViewHost::start(HWND window, const std::wstring& rendererDir,
                        const std::wstring& userDataDir, std::wstring* error) {
  window_ = window;
  rendererDir_ = rendererDir;

  CreateEnvironmentFn create = createEnvironmentFunction();
  if (!create) {
    if (error) *error = L"未找到 WebView2Loader.dll";
    return false;
  }

  ensureDir(userDataDir);
  ICoreWebView2EnvironmentOptions* options = nullptr;
  HRESULT hr = create(L"", userDataDir.c_str(), options, new EnvironmentHandler(this));
  if (FAILED(hr)) {
    logFailure("CreateCoreWebView2EnvironmentWithOptions", hr);
    if (error) *error = L"WebView2 环境创建失败";
    return false;
  }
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

  // 透明背景 + 系统亚克力，让 CSS 的半透明玻璃层透出桌面
  ICoreWebView2Controller2* controller2 = nullptr;
  if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller2,
                                           reinterpret_cast<void**>(&controller2))) &&
      controller2) {
    COREWEBVIEW2_COLOR color = {0, 0, 0, 0};
    if (!kTransparentWebView) {
      color.R = 0x14;
      color.G = 0x15;
      color.B = 0x1C;
      color.A = 0xFF;
    }
    controller2->put_DefaultBackgroundColor(color);
    controller2->Release();
  }

  // 外部拖放交给宿主的 IDropTarget，保证能拿到真实路径（含目录）
  ICoreWebView2Controller4* controller4 = nullptr;
  if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller4,
                                           reinterpret_cast<void**>(&controller4))) &&
      controller4) {
    controller4->put_AllowExternalDrop(FALSE);
    controller4->Release();
  } else {
    appendLog(exeDir(), "webview2", "controller4 unavailable, external drop stays inside webview");
  }

  ICoreWebView2Settings* settings = nullptr;
  if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
    settings->put_IsScriptEnabled(TRUE);
    settings->put_IsWebMessageEnabled(TRUE);
    settings->put_AreDefaultScriptDialogsEnabled(TRUE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_AreDevToolsEnabled(TRUE);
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
        kVirtualHost, rendererDir_.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
    if (FAILED(mapHr)) logFailure("SetVirtualHostNameToFolderMapping", mapHr);
    // 图标目录同样映射成 https 源：页面按 URL 取图，Chromium 自己缓存，
    // 不必每次 launcher:list 都把 PNG 转 base64 塞进消息体
    for (const auto& extra : extraHosts_) {
      HRESULT extraHr = webview3->SetVirtualHostNameToFolderMapping(
          extra.first.c_str(), extra.second.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
      if (FAILED(extraHr)) logFailure("SetVirtualHostNameToFolderMapping(extra)", extraHr);
    }
    webview3->Release();
  } else {
    appendLog(exeDir(), "webview2", "corewebview2_3 unavailable, virtual host skipped");
  }

  std::string bridgeScript = readTextFile(joinPath(rendererDir_, L"bridge.js"));
  if (!bridgeScript.empty()) {
    webview_->AddScriptToExecuteOnDocumentCreated(toWide(bridgeScript).c_str(), nullptr);
  } else {
    appendLog(exeDir(), "webview2", "bridge.js missing, renderer has no qingyan api");
  }

  EventRegistrationToken messageToken{};
  webview_->add_WebMessageReceived(new MessageHandler(this), &messageToken);

  EventRegistrationToken navigationToken{};
  webview_->add_NavigationCompleted(new NavigationHandler(), &navigationToken);

  webview_->Navigate(std::wstring(L"https://").append(kVirtualHost).append(L"/index.html").c_str());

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
  webview_->PostWebMessageAsJson(toWide(json).c_str());
}

void WebViewHost::postReply(long long id, const Json& result) {
  Json message = Json::object();
  message.set("id", static_cast<double>(id));
  message.set("ok", true);
  message.set("result", result);
  postJson(message.dump(0));
}

void WebViewHost::postError(long long id, const std::string& text) {
  Json message = Json::object();
  message.set("id", static_cast<double>(id));
  message.set("ok", false);
  message.set("error", text);
  postJson(message.dump(0));
}

void WebViewHost::postEvent(const std::string& eventName, const Json& payload) {
  Json message = payload.isObject() ? payload : Json::object();
  message.set("event", eventName);
  postJson(message.dump(0));
}

void WebViewHost::pushWindowState(bool maximized, bool focused) {
  Json state = Json::object();
  state.set("maximized", maximized);
  state.set("focused", focused);
  postEvent("window:state", state);
}

void WebViewHost::pushDragState(const std::string& state) {
  Json payload = Json::object();
  payload.set("state", state);
  postEvent("drag", payload);
}

void WebViewHost::pushDropPaths(const std::vector<std::wstring>& paths) {
  Json payload = Json::object();
  Json list = Json::array();
  for (const auto& path : paths) list.push(toUtf8(path));
  payload.set("paths", list);
  postEvent("drop", payload);
}

void WebViewHost::focusWebView() {
  if (!controller_) return;
  controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

void WebViewHost::onWebMessage(const std::string& payload) {
  bool ok = false;
  Json message = Json::parse(payload, &ok);
  if (!ok || !message.isObject()) {
    appendLog(exeDir(), "webview2", "malformed message from renderer");
    return;
  }

  double rawId = message.numAt("id", -1.0);
  std::string method = message.strAt("method");
  if (rawId < 0 || method.empty()) return;

  const Json* args = message.find("args");
  if (requestHandler_) requestHandler_(static_cast<long long>(rawId), method, args ? *args : Json());
}

}  // namespace qy
