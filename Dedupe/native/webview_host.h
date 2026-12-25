// WebView2 宿主：创建环境/控制器、注入桥接脚本、承载 JSON-RPC 通道，
// 并把本地图片挂到 https://file.dedupe.local 供页面直接当缩略图显示。
#pragma once

#include <windows.h>

#include <functional>
#include <string>

#include "json.h"

struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;

namespace dd {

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
  bool ready() const { return webview_ != nullptr; }
  HWND childWindow() const { return childWindow_; }

  // 供 COM 回调使用
  bool onEnvironment(ICoreWebView2Environment* environment);
  bool onController(ICoreWebView2Controller* controller);
  void onWebMessage(const std::string& payload, const std::wstring& source);

  // 供图片资源处理器使用
  bool createFileResponse(const std::wstring& uri, void** response);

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
  bool devToolsEnabled_ = false;  // 只在设置了 DEDUPE_DEVTOOLS_PORT 时打开（自动化测试用）
  RequestHandler requestHandler_;
};

}  // namespace dd
