#include "webview_host.h"

#include <WebView2.h>
#include <shlwapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "dedupe.h"
#include "util.h"

#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"

namespace dd {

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

std::string lowerText(const std::wstring& text) {
  std::string lower = qy::toUtf8(text);
  for (auto& c : lower) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
  return lower;
}

std::string mimeOfFile(const std::wstring& name) {
  std::string lower = lowerText(name);
  auto ends = [&lower](const char* suffix) {
    size_t length = strlen(suffix);
    return lower.size() >= length && lower.compare(lower.size() - length, length, suffix) == 0;
  };
  if (ends(".png")) return "image/png";
  if (ends(".jpg") || ends(".jpeg") || ends(".jpe") || ends(".jfif")) return "image/jpeg";
  if (ends(".gif")) return "image/gif";
  if (ends(".webp")) return "image/webp";
  if (ends(".bmp") || ends(".dib")) return "image/bmp";
  if (ends(".ico")) return "image/x-icon";
  if (ends(".tif") || ends(".tiff")) return "image/tiff";
  if (ends(".svg")) return "image/svg+xml";
  if (ends(".avif") || ends(".heic") || ends(".heif")) return "image/avif";
  return std::string();
}

std::string decodeBase64Url(const std::string& token) {
  std::string input = token;
  for (auto& c : input) {
    if (c == '-') c = '+';
    else if (c == '_') c = '/';
  }
  while (input.size() % 4) input += '=';
  std::string bytes;
  for (size_t i = 0; i + 3 < input.size(); i += 4) {
    int value = 0;
    int bits = 0;
    for (int j = 0; j < 4; ++j) {
      char c = input[i + j];
      int digit;
      if (c >= 'A' && c <= 'Z') digit = c - 'A';
      else if (c >= 'a' && c <= 'z') digit = c - 'a' + 26;
      else if (c >= '0' && c <= '9') digit = c - '0' + 52;
      else if (c == '+') digit = 62;
      else if (c == '/') digit = 63;
      else continue;
      value = (value << 6) | digit;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        bytes.push_back(static_cast<char>((value >> bits) & 0xFF));
      }
    }
  }
  return bytes;
}

// 用于注入启动参数的最小 ICoreWebView2EnvironmentOptions 实现（仅供调试端口使用）。
class DevToolsOptions : public ICoreWebView2EnvironmentOptions {
 public:
  DevToolsOptions() : ref_(1) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2EnvironmentOptions)) {
      *ppv = static_cast<ICoreWebView2EnvironmentOptions*>(this);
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

  HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* value) override {
    return copyOut(arguments, value);
  }
  HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR value) override {
    arguments = value ? value : L"";
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* value) override { return copyOut(language, value); }
  HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR value) override {
    language = value ? value : L"";
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* value) override {
    return copyOut(version, value);
  }
  HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR value) override {
    version = value ? value : L"";
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
    if (!allow) return E_POINTER;
    *allow = allowSso;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL allow) override {
    allowSso = allow;
    return S_OK;
  }

  std::wstring arguments;
  std::wstring language;
  std::wstring version;
  BOOL allowSso = FALSE;

 private:
  ~DevToolsOptions() {}

  static HRESULT copyOut(const std::wstring& text, LPWSTR* value) {
    if (!value) return E_POINTER;
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    *value = static_cast<LPWSTR>(::CoTaskMemAlloc(bytes));
    if (!*value) return E_OUTOFMEMORY;
    memcpy(*value, text.c_str(), bytes);
    return S_OK;
  }

  LONG ref_;
};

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
    if (FAILED(result) || !environment) return S_OK;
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
    if (FAILED(result) || !controller) return S_OK;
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
    // 消息来源必须是本应用页面：防止被拖入的外部页面调用 chrome.webview.postMessage 操作宿主
    LPWSTR source = nullptr;
    args->get_Source(&source);
    std::wstring origin = source ? std::wstring(source) : std::wstring();
    if (source) CoTaskMemFree(source);
    LPWSTR text = nullptr;
    if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text) {
      host_->onWebMessage(qy::toUtf8(text), origin);
      CoTaskMemFree(text);
      return S_OK;
    }
    LPWSTR payload = nullptr;
    if (SUCCEEDED(args->get_WebMessageAsJson(&payload)) && payload) {
      host_->onWebMessage(qy::toUtf8(payload), origin);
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
    (void)args;
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

// 只允许停留在本应用页面：拖入的链接 / 文件若触发跳转到外部页面一律拦下
class NavigationStartingHandler : public ICoreWebView2NavigationStartingEventHandler {
 public:
  explicit NavigationStartingHandler(const std::wstring& allowedPrefix)
      : allowedPrefix_(allowedPrefix) {}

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
    args->get_Uri(&uri);
    std::wstring target = uri ? std::wstring(uri) : std::wstring();
    if (uri) CoTaskMemFree(uri);
    if (target.compare(0, allowedPrefix_.size(), allowedPrefix_) != 0) {
      args->put_Cancel(TRUE);
    }
    return S_OK;
  }

 private:
  std::wstring allowedPrefix_;
  LONG ref_ = 1;
};

// 禁止页面弹出新窗口（window.open / target=_blank）：弹窗不受主窗口导航拦截约束
class NewWindowRequestedHandler : public ICoreWebView2NewWindowRequestedEventHandler {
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
    args->put_Handled(TRUE);
    return S_OK;
  }

 private:
  LONG ref_ = 1;
};

// 页面与缩略图资源都挂在虚拟主机上：只信任 https://app.dedupe.local/ 发来的消息
const wchar_t* const kAllowedPagePrefix = L"https://app.dedupe.local/";
bool isAllowedPageSource(const std::wstring& source) {
  size_t length = wcslen(kAllowedPagePrefix);
  return source.size() >= length && _wcsnicmp(source.c_str(), kAllowedPagePrefix, length) == 0;
}

// 本地图片：宿主直接把磁盘文件流回页面，避免 https 页面加载 file:// 被 Chromium 拦掉
class FileResourceHandler : public ICoreWebView2WebResourceRequestedEventHandler {
 public:
  explicit FileResourceHandler(WebViewHost* host) : host_(host) {}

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
    if (!args) return S_OK;
    ICoreWebView2WebResourceRequest* request = nullptr;
    LPWSTR uri = nullptr;
    if (FAILED(args->get_Request(&request)) || !request) return S_OK;
    request->get_Uri(&uri);
    if (!uri) {
      request->Release();
      return S_OK;
    }
    void* response = nullptr;
    bool ok = host_->createFileResponse(std::wstring(uri), &response);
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

// 运行时版本号不能写死：WebView2 一升级，写死的值就和实际浏览器对不上，
// 传 AdditionalBrowserArguments 时会直接 E_INVALIDARG。这里从注册表读实际版本。
std::wstring installedWebViewVersion() {
  const wchar_t* const keys[] = {
      L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\"
      L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
      L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\"
      L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"};
  wchar_t buffer[64] = {};
  for (const wchar_t* key : keys) {
    DWORD size = sizeof(buffer);
    buffer[0] = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"pv", RRF_RT_REG_SZ, nullptr, buffer, &size) ==
            ERROR_SUCCESS &&
        buffer[0] != 0) {
      return buffer;
    }
  }
  return std::wstring();
}

}  // namespace

WebViewHost::~WebViewHost() { stop(); }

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
    if (error) *error = L"未找到 WebView2Loader.dll（应与 Dedupe.exe 同目录）";
    return false;
  }

  qy::ensureDir(userDataDir);
  // 设置 DEDUPE_DEVTOOLS_PORT 时开启远程调试端口，仅用于自动化测试，正常运行不受影响。
  DevToolsOptions* debugOptions = nullptr;
  wchar_t portBuffer[16] = {};
  if (::GetEnvironmentVariableW(L"DEDUPE_DEVTOOLS_PORT", portBuffer, 16) > 0) {
    debugOptions = new DevToolsOptions();
    debugOptions->arguments = L"--remote-debugging-port=";
    debugOptions->arguments += portBuffer;
    debugOptions->arguments += L" --remote-debugging-address=127.0.0.1";
    debugOptions->language = L"zh-CN";
    debugOptions->version = installedWebViewVersion();
  }
  // 调试端口只给自动化测试用：没有这个环境变量就彻底关掉 DevTools 与远程调试
  devToolsEnabled_ = debugOptions != nullptr;
  HRESULT hr = create(L"", userDataDir.c_str(), debugOptions, new EnvironmentHandler(this));
  if (debugOptions) debugOptions->Release();
  if (FAILED(hr)) {
    logFailure("CreateCoreWebView2EnvironmentWithOptions", hr);
    if (error) *error = L"WebView2 环境创建失败";
    return false;
  }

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

  ICoreWebView2Controller2* controller2 = nullptr;
  if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller2,
                                           reinterpret_cast<void**>(&controller2))) &&
      controller2) {
    COREWEBVIEW2_COLOR color = {0, 0, 0, 0};
    controller2->put_DefaultBackgroundColor(color);
    controller2->Release();
  }

  // 禁止把外部文件/链接拖进窗口：拖入的页面一旦被加载就能通过 chrome.webview 调宿主指令
  ICoreWebView2Controller4* controller4 = nullptr;
  if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller4,
                                           reinterpret_cast<void**>(&controller4))) &&
      controller4) {
    controller4->put_AllowExternalDrop(FALSE);
    controller4->Release();
  }

  ICoreWebView2Settings* settings = nullptr;
  if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
    settings->put_IsScriptEnabled(TRUE);
    settings->put_IsWebMessageEnabled(TRUE);
    settings->put_AreDefaultScriptDialogsEnabled(TRUE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_AreDevToolsEnabled(devToolsEnabled_ ? TRUE : FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_AreHostObjectsAllowed(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    settings->put_IsBuiltInErrorPageEnabled(TRUE);
    settings->Release();
  }

  // 只允许停留在本应用页面：外部跳转（拖入链接、页面内点击链接）一律拦截
  EventRegistrationToken navigationStartingToken{};
  webview_->add_NavigationStarting(
      new NavigationStartingHandler(kAllowedPagePrefix), &navigationStartingToken);
  // 弹窗一律拒绝
  EventRegistrationToken newWindowToken{};
  webview_->add_NewWindowRequested(new NewWindowRequestedHandler(), &newWindowToken);

  ICoreWebView2_3* webview3 = nullptr;
  if (SUCCEEDED(webview_->QueryInterface(IID_ICoreWebView2_3,
                                         reinterpret_cast<void**>(&webview3))) &&
      webview3) {
    HRESULT mapHr = webview3->SetVirtualHostNameToFolderMapping(
        kPageHost, pageDir_.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
    if (FAILED(mapHr)) logFailure("SetVirtualHostNameToFolderMapping", mapHr);
    webview3->Release();
  }

  webview_->AddWebResourceRequestedFilter(
      std::wstring(L"https://").append(kFileHost).append(L"/*").c_str(),
      COREWEBVIEW2_WEB_RESOURCE_CONTEXT_IMAGE);
  EventRegistrationToken resourceToken{};
  webview_->add_WebResourceRequested(new FileResourceHandler(this), &resourceToken);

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
  webview_->add_NavigationCompleted(new NavigationHandler(), &navigationToken);

  webview_->Navigate(std::wstring(L"https://").append(kPageHost).append(L"/index.html").c_str());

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

bool WebViewHost::createFileResponse(const std::wstring& uri, void** response) {
  if (!environment_ || !response) return false;

  size_t slash = uri.find_last_of(L'/');
  std::wstring token = slash == std::wstring::npos ? std::wstring() : uri.substr(slash + 1);
  size_t query = token.find_first_of(L"?#");
  if (query != std::wstring::npos) token.resize(query);

  std::string pathBytes = decodeBase64Url(qy::toUtf8(token));
  if (pathBytes.empty()) {
    ICoreWebView2WebResourceResponse* empty = nullptr;
    environment_->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", &empty);
    *response = empty;
    return empty != nullptr;
  }
  std::wstring path = qy::toWide(pathBytes);
  std::string mime = mimeOfFile(path);
  if (mime.empty() || !qy::fileExists(path)) {
    ICoreWebView2WebResourceResponse* empty = nullptr;
    environment_->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", &empty);
    *response = empty;
    return empty != nullptr;
  }

  IStream* stream = nullptr;
  if (!SUCCEEDED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE,
                                        nullptr, &stream)) ||
      !stream) {
    return false;
  }

  std::wstring headers = L"Content-Type: " + qy::toWide(mime) + L"\r\nCache-Control: max-age=120";
  ICoreWebView2WebResourceResponse* created = nullptr;
  environment_->CreateWebResourceResponse(stream, 200, L"OK", headers.c_str(), &created);
  stream->Release();
  *response = created;
  return created != nullptr;
}

void WebViewHost::onWebMessage(const std::string& payload, const std::wstring& source) {
  if (!isAllowedPageSource(source)) {
    qy::appendLog(qy::exeDir(), "webview2", "rejected message from untrusted source");
    return;
  }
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

}  // namespace dd
