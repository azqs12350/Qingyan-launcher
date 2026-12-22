// WebView2 宿主：创建环境/控制器、注入桥接脚本、承载与渲染层的 JSON 消息通道。
#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "json.h"

// WebView2 的 COM 接口只在 .cpp 里完整引入，这里前向声明即可
struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;

namespace qy {

class WebViewHost {
 public:
  using RequestHandler =
      std::function<void(long long id, const std::string& method, const Json& args)>;

  WebViewHost() = default;
  ~WebViewHost();

  bool start(HWND window, const std::wstring& rendererDir, const std::wstring& userDataDir,
             std::wstring* error);
  void stop();

  void setRequestHandler(RequestHandler handler) { requestHandler_ = std::move(handler); }

  // 额外的本地目录映射（图标等资源直接走 https，不再把图片塞进 IPC JSON）
  void mapHost(const std::wstring& host, const std::wstring& dir) {
    extraHosts_.push_back(std::make_pair(host, dir));
  }

  void setBounds(int width, int height);
  void postJson(const std::string& json);
  void postReply(long long id, const Json& result);
  void postError(long long id, const std::string& message);
  void postEvent(const std::string& eventName, const Json& payload);
  void pushWindowState(bool maximized, bool focused);
  void pushDragState(const std::string& state);
  void pushDropPaths(const std::vector<std::wstring>& paths);
  void focusWebView();
  bool ready() const { return webview_ != nullptr; }
  HWND childWindow() const { return childWindow_; }

  // 供 COM 回调使用
  bool onEnvironment(ICoreWebView2Environment* environment);
  bool onController(ICoreWebView2Controller* controller);
  void onWebMessage(const std::string& payload);

 private:
  bool attachWebView(ICoreWebView2Controller* controller);
  void logFailure(const char* stage, HRESULT hr);

  HWND window_ = nullptr;
  HWND childWindow_ = nullptr;
  ICoreWebView2Environment* environment_ = nullptr;
  ICoreWebView2Controller* controller_ = nullptr;
  ICoreWebView2* webview_ = nullptr;
  std::wstring rendererDir_;
  std::vector<std::pair<std::wstring, std::wstring>> extraHosts_;
  RequestHandler requestHandler_;
};

}  // namespace qy
