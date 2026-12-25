// WebView2 宿主：创建环境/控制器、注入桥接脚本、承载 JSON-RPC 通道。
#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <string>

#include "json.h"

struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;

namespace mc {

class WebViewHost {
 public:
  using RequestHandler =
      std::function<void(long long id, const std::string& method, const qy::Json& args)>;

  WebViewHost() = default;
  ~WebViewHost();

  bool start(HWND window, const std::wstring& pageDir, const std::wstring& userDataDir,
             const std::wstring& bootScript, std::wstring* error);
  void stop();

  void setRequestHandler(RequestHandler handler) { requestHandler_ = std::move(handler); }

  void setBounds(int width, int height);
  void postJson(const std::string& json);
  void postReply(long long id, const qy::Json& result);
  void postError(long long id, const std::string& message);
  void postEvent(const std::string& eventName, const qy::Json& payload);
  void focusWebView();
  // 托盘常驻时挂起浏览器进程：隐藏窗口 → TrySuspend，显示时 Resume。
  // 挂起后页面不执行脚本，调用方需要在 Resume 之后再补发状态。
  void setSuspended(bool suspended);
  bool suspended() const { return suspended_; }
  // 长时间隐藏后彻底关闭控制器（浏览器进程随之退出），只保留环境对象；
  // 再次显示时用 reopen() 按同一环境重建，页面重新加载后自己会走 app:initial
  void closeView();
  bool reopen(HWND window, std::wstring* error);
  bool hasEnvironment() const { return environment_ != nullptr; }
  bool ready() const { return webview_ != nullptr; }
  HWND childWindow() const { return childWindow_; }

  bool onEnvironment(ICoreWebView2Environment* environment);
  bool onController(ICoreWebView2Controller* controller);
  void onWebMessage(const std::string& payload);

 // 私有实现
 private:
  bool attachWebView(ICoreWebView2Controller* controller);
  void detachEventHandlers();
  void logFailure(const char* stage, HRESULT hr);

  HWND window_ = nullptr;
  HWND childWindow_ = nullptr;
  ICoreWebView2Environment* environment_ = nullptr;
  ICoreWebView2Controller* controller_ = nullptr;
  ICoreWebView2* webview_ = nullptr;
  long long messageTokenValue_ = 0;
  long long navigationTokenValue_ = 0;
  bool messageHandlerAttached_ = false;
  bool navigationHandlerAttached_ = false;
  std::wstring pageDir_;
  std::wstring bootScript_;
  RequestHandler requestHandler_;
  bool suspended_ = false;
  bool suspendUnsupported_ = false;
  // 存活性令牌：异步 COM 回调先检查它是否过期，宿主销毁后晚到的回调直接放弃
  std::shared_ptr<int> alive_ = std::make_shared<int>(1);
};

}  // namespace mc
