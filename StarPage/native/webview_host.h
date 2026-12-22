// WebView2 宿主：创建环境/控制器、注入桥接脚本、承载 JSON-RPC 通道，
// 并把附件目录挂到 https://attach.starpage.local 供页面预览图片。
#pragma once

#include <windows.h>

#include <functional>
#include <mutex>
#include <string>

#include "json.h"

struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;

namespace sp {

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

  // 附件目录（登录 / 换账号后会变，交给资源处理器按需读取）
  void setAttachDir(const std::wstring& dir);
  std::wstring attachDir() const;

  // 供 COM 回调使用
  bool onEnvironment(ICoreWebView2Environment* environment);
  bool onController(ICoreWebView2Controller* controller);
  void onWebMessage(const std::string& payload);
  void onProcessFailed();  // 渲染进程退出后自动重载，别留白窗

  // 供附件资源处理器使用
  bool createAttachResponse(const std::wstring& uri, void** response);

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

  mutable std::mutex attachMutex_;
  std::wstring attachDir_;
};

}  // namespace sp
