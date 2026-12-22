// WebView2 宿主：创建环境 / 控制器、注入桥接脚本、承载 JSON-RPC 通道。
#pragma once

#include <windows.h>

#include <functional>
#include <string>

#include "json.h"

struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;

namespace cl {

// 渲染进程崩溃后由 COM 回调发给窗口线程的重载请求
inline constexpr UINT kWebViewReloadMessage = WM_APP + 7;

class WebViewHost {
 public:
  using RequestHandler =
      std::function<void(long long id, const std::string& method, const qy::Json& args)>;

  WebViewHost() = default;
  ~WebViewHost();

  bool start(HWND window, const std::wstring& pageDir, const std::wstring& userDataDir,
             const std::wstring& bootScript, std::wstring* error);
  void stop();
  // 渲染进程崩溃后重载页面，连续崩溃超过阈值就不再重试
  void onProcessFailed(int kind);
  void reload();

  void setRequestHandler(RequestHandler handler) { requestHandler_ = std::move(handler); }

  void setBounds(int width, int height);
  void postJson(const std::string& json);
  void postReply(long long id, const qy::Json& result);
  void postError(long long id, const std::string& message);
  void postEvent(const std::string& eventName, const qy::Json& payload);
  void focusWebView();
  bool ready() const { return webview_ != nullptr; }
  HWND childWindow() const { return childWindow_; }

  // 供 COM 回调使用
  bool onEnvironment(ICoreWebView2Environment* environment);
  bool onController(ICoreWebView2Controller* controller);
  void onWebMessage(const std::string& payload);
  void onNavigationCompleted();
 private:
  bool attachWebView(ICoreWebView2Controller* controller);
  void logFailure(const char* stage, HRESULT hr);

  HWND window_ = nullptr;
  HWND childWindow_ = nullptr;
  ICoreWebView2Environment* environment_ = nullptr;
  ICoreWebView2Controller* controller_ = nullptr;
  ICoreWebView2* webview_ = nullptr;
  std::wstring pageDir_;
  std::wstring bootScript_;
  RequestHandler requestHandler_;
  int reloadCount_ = 0;
};

}  // namespace cl
