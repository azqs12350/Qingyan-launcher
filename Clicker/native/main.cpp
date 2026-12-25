// 连点器原生版：Win32 无边框窗口 + 系统材质 + 托盘 + 全局键盘钩子，
// 界面仍是原来的 HTML/CSS/JS（由 WebView2 承载），主进程换成这里的 C++。
#include <windows.h>
#include <windowsx.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// 未公开接口与 COM 引用计数实现的兼容性告警
#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Wdelete-non-virtual-dtor"

#include "clicker.h"
#include "util.h"
#include "webview_host.h"

namespace {

const UINT WM_APP_SHOW = WM_APP + 1;
const UINT WM_APP_TRAY = WM_APP + 2;
const UINT WM_APP_CLICK_STATUS = WM_APP + 3;
const UINT WM_APP_PLAYER_DONE = WM_APP + 4;
const UINT WM_APP_KEYDOWN = WM_APP + 5;
const UINT WM_APP_WARN = WM_APP + 6;

const UINT_PTR kAttachTimer = 1;
const UINT_PTR kCaptureTimer = 3;
const int kAttachTriesLimit = 60;
const int kCaptureTimeoutMs = 30000;

const UINT TRAY_UID = 1;
const UINT ID_TRAY_SHOW = 1;
const UINT ID_TRAY_QUIT = 2;
const UINT ID_TRAY_TOGGLE = 3;

const UINT kHotkeyToggle = 0x434B;  // F8
const UINT kHotkeyStop = 0x434C;    // F9

const int kMinWidth = 440;
const int kMinHeight = 580;
const int kDefaultWidth = 480;
const int kDefaultHeight = 720;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HWND g_webviewChild = nullptr;
HICON g_trayIcon = nullptr;
HANDLE g_singleMutex = nullptr;
HHOOK g_keyboardHook = nullptr;
bool g_quitting = false;
bool g_trayAdded = false;
bool g_accentApplied = false;
bool g_capturing = false;
bool g_modalOpen = false;
int g_attachTries = 0;
COLORREF g_fallbackBg = RGB(0x0E, 0x0F, 0x14);
std::set<DWORD> g_pressedKeys;

std::unique_ptr<cl::App> g_app;
std::unique_ptr<cl::WebViewHost> g_view;
std::unique_ptr<cl::MouseClicker> g_clicker;
std::unique_ptr<cl::KeyboardPlayer> g_player;

/* ------------------------------------------------------------- 系统材质 */

struct AccentPolicyLocal {
  int state;
  int flags;
  int gradientColor;
  int animationId;
};

struct CompositionAttribDataLocal {
  int attribute;
  void* data;
  SIZE_T size;
};

int systemBuild() {
  typedef LONG(WINAPI * RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
  static int cached = -1;
  if (cached >= 0) return cached;
  cached = 0;
  auto fn = reinterpret_cast<RtlGetVersionFn>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  if (!fn) return cached;
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  if (fn(&info) == 0) cached = static_cast<int>(info.dwBuildNumber);
  return cached;
}

void applyBackdrop(HWND window) {
  int corner = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(window, 33, &corner, sizeof(corner));

  DWORD borderNone = 0xFFFFFFFEu;  // DWMWA_COLOR_NONE
  DwmSetWindowAttribute(window, 34, &borderNone, sizeof(borderNone));

  // 把 DWM 玻璃框延伸满整个窗口：否则云母只在 WS_THICKFRAME 的 6~8px 边框带里绘制，
  // 窗口四周会多出一圈灰蒙蒙的粗边，圆角也接不上（星页/内存清理同款修复）。
  MARGINS glassFrame = {-1, -1, -1, -1};
  DwmExtendFrameIntoClientArea(window, &glassFrame);

  HRESULT result = E_FAIL;
  if (systemBuild() >= 22000) {
    int backdrop = 2;  // DWMSBT_MAINWINDOW
    result = DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop));
  }

  typedef BOOL(WINAPI * SetCompositionFn)(HWND, CompositionAttribDataLocal*);
  auto setComposition = reinterpret_cast<SetCompositionFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
  bool accent = false;
  if (setComposition && FAILED(result)) {
    AccentPolicyLocal policy{};
    policy.state = 4;                   // ACCENT_ENABLE_ACRYLICBLURBEHIND
    policy.flags = 2;
    policy.gradientColor = 0xB01C1614;  // ABGR
    CompositionAttribDataLocal data{};
    data.attribute = 19;                // WCA_ACCENT_POLICY
    data.data = &policy;
    data.size = sizeof(policy);
    accent = setComposition(window, &data) != FALSE;
  }
  g_accentApplied = SUCCEEDED(result) || accent;

  BOOL dark = TRUE;
  DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));
}

/* ---------------------------------------------------------------- 托盘 */

HICON trayIconHandle() {
  HICON icon = static_cast<HICON>(LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)));
  if (icon) return icon;
  return LoadIconW(nullptr, IDI_APPLICATION);
}

void addTrayIcon() {
  if (g_trayAdded || !g_window) return;
  g_trayIcon = trayIconHandle();
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  data.uCallbackMessage = WM_APP_TRAY;
  data.hIcon = g_trayIcon;
  wcsncpy_s(data.szTip, L"鼠标连点器 · 已停止", _TRUNCATE);
  g_trayAdded = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
}

void updateTrayTip(const std::wstring& text) {
  if (!g_trayAdded || !g_window) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  data.uFlags = NIF_TIP;
  wcsncpy_s(data.szTip, text.c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

void removeTrayIcon() {
  if (!g_trayAdded) return;
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g_window;
  data.uID = TRAY_UID;
  Shell_NotifyIconW(NIM_DELETE, &data);
  g_trayAdded = false;
}

BOOL CALLBACK findWindowProc(HWND window, LPARAM param) {
  wchar_t className[128] = {0};
  GetClassNameW(window, className, 127);
  if (wcscmp(className, cl::kWindowClass) == 0) {
    *reinterpret_cast<HWND*>(param) = window;
    return FALSE;
  }
  return TRUE;
}

// FindWindowW 在某些桌面/远程会话里会漏找，补一层 EnumWindows
HWND findClickerWindow() {
  HWND found = FindWindowW(cl::kWindowClass, nullptr);
  if (found) return found;
  HWND result = nullptr;
  EnumWindows(findWindowProc, reinterpret_cast<LPARAM>(&result));
  return result;
}

void showTrayMenu() {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示窗口");
  bool running = g_clicker && g_clicker->running();
  AppendMenuW(menu, MF_STRING, ID_TRAY_TOGGLE, running ? L"停止连点 (F9)" : L"开始连点 (F8)");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"退出连点器");

  POINT cursor{};
  GetCursorPos(&cursor);
  SetForegroundWindow(g_window);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, cursor.x, cursor.y, 0,
                 g_window, nullptr);
  // 托盘菜单的常见坑：不补一条空消息，点菜单外面时菜单可能不消失
  PostMessageW(g_window, WM_NULL, 0, 0);
  DestroyMenu(menu);
}

/* -------------------------------------------------------------- 窗口行为 */

void showMainWindow() {
  if (!g_window) return;
  bool wasHidden = !IsWindowVisible(g_window);
  if (IsIconic(g_window)) ShowWindow(g_window, SW_RESTORE);
  ShowWindow(g_window, SW_SHOWNORMAL);
  SetForegroundWindow(g_window);
  if (g_view) g_view->focusWebView();

  if (wasHidden) {
    SetWindowPos(g_window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    RedrawWindow(g_window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    DwmFlush();
  }
}

void beginQuit() {
  if (g_quitting) return;
  g_quitting = true;
  removeTrayIcon();

  if (g_clicker) g_clicker->stop();
  if (g_player) g_player->stop();

  if (g_window) {
    RECT frame{};
    GetWindowRect(g_window, &frame);
    if (g_app) {
      g_app->saveWindowPlacement(frame.left, frame.top, frame.right - frame.left,
                                 frame.bottom - frame.top);
    }
    DestroyWindow(g_window);
  }
}

bool requestQuit() {
  if (!g_clicker || !g_player) return true;
  bool clicking = g_clicker->running();
  bool playing = g_player->running();
  if (!clicking && !playing) return true;
  const wchar_t* text = L"连点正在进行中，确定要退出吗？";
  if (clicking && playing) text = L"连点和按键映射都在执行中，确定要退出吗？";
  else if (playing) text = L"按键映射正在执行中，确定要退出吗？";
  if (MessageBoxW(g_window, text, L"确认退出", MB_YESNO | MB_ICONQUESTION) != IDYES) {
    return false;
  }
  return true;
}

/* -------------------------------------------------------------- 事件推送 */

qy::Json stateJson() {
  qy::Json state = qy::Json::object();
  state.set("running", g_clicker && g_clicker->running());
  state.set("count", static_cast<double>(g_clicker ? g_clicker->count() : 0));
  return state;
}

void pushClickStatus(const std::string& state, long long count) {
  if (!g_view || !g_window) return;
  qy::Json payload = qy::Json::object();
  payload.set("state", state);
  payload.set("count", static_cast<double>(count));
  g_view->postEvent("clicker:status", payload);
  // 托盘悬停提示跟着状态走，不用开窗也知道是否在跑
  if (state == "running") {
    updateTrayTip(L"鼠标连点器 · 运行中 · " + std::to_wstring(count) + L" 次");
  } else if (state == "completed") {
    updateTrayTip(L"鼠标连点器 · 已完成 · " + std::to_wstring(count) + L" 次");
  } else {
    updateTrayTip(L"鼠标连点器 · 已停止");
  }
}

void pushCaptureKey(const std::string& name) {
  if (!g_view || !g_window) return;
  qy::Json payload = qy::Json::object();
  payload.set("name", name);
  g_view->postEvent("capture:key", payload);
}

void pushCaptureCancel() {
  if (g_view && g_window) g_view->postEvent("capture:cancel", qy::Json::object());
}

void pushInputWarning(const std::string& text) {
  if (!g_view || !g_window) return;
  qy::Json payload = qy::Json::object();
  payload.set("text", text);
  g_view->postEvent("input:warning", payload);
}

/* ------------------------------------------------------------ 连点 / 映射 */

cl::ClickTarget clickTargetFromConfig(const qy::Json& config) {
  cl::ClickTarget target;
  target.fixed = config.strAt("click_mode", "cursor") == "fixed";
  target.x = static_cast<int>(config.numAt("click_x", 0));
  target.y = static_cast<int>(config.numAt("click_y", 0));
  target.jitter = static_cast<int>(config.numAt("click_jitter", 0));
  return target;
}

void startClickingFromConfig() {
  if (!g_app || !g_clicker) return;
  qy::Json config = g_app->configSnapshot();
  int interval = static_cast<int>(config.numAt("click_interval", 100));
  std::string button = config.strAt("click_button", "left");
  long long maxClicks = static_cast<long long>(config.numAt("max_clicks", 0));
  int hold = static_cast<int>(config.numAt("click_hold", 0));
  cl::ClickTarget target = clickTargetFromConfig(config);
  if (!g_clicker->start(interval, button, maxClicks, hold, target)) return;
  qy::appendLogF(g_app->logsDir(), "clicker",
                 "start interval=%dms button=%s max=%lld hold=%dms mode=%s jitter=%d",
                 interval, button.c_str(), maxClicks, hold, target.fixed ? "fixed" : "cursor",
                 target.jitter);
}

void stopClicking() {
  if (!g_clicker) return;
  long long count = g_clicker->count();
  if (g_clicker->stop()) {
    qy::appendLogF(g_app->logsDir(), "clicker", "stop count=%lld", count);
  }
}

void toggleClicking() {
  if (!g_clicker) return;
  if (g_clicker->running()) {
    stopClicking();
  } else {
    startClickingFromConfig();
  }
}

void executeMapping(const qy::Json& mapping) {
  if (!g_player) return;
  const qy::Json* sequence = mapping.find("sequence");
  if (!sequence) return;
  std::vector<cl::KeyStep> steps = cl::parseSequence(*sequence);
  if (steps.empty()) return;
  int interval = static_cast<int>(mapping.numAt("interval_ms", 50));
  int repeat = static_cast<int>(mapping.numAt("repeat", 0));
  g_player->execute(steps, interval, repeat);
}

/* 触发键 → 映射的索引：按键热路径不再每次都深拷贝整份配置 */
std::unordered_map<std::string, qy::Json> g_triggerIndex;
bool g_triggerIndexReady = false;

void invalidateTriggerIndex() {
  g_triggerIndexReady = false;
  g_triggerIndex.clear();
}

void ensureTriggerIndex() {
  if (g_triggerIndexReady || !g_app) return;
  g_triggerIndex.clear();
  qy::Json mappings = g_app->mappings();  // 只在配置变化后才拷这一次
  for (const auto& mapping : mappings.items()) {
    if (!mapping.boolAt("enabled", true)) continue;
    const qy::Json* triggers = mapping.find("triggers");
    if (!triggers || !triggers->isArray()) continue;
    for (const auto& trigger : triggers->items()) {
      if (!trigger.isString()) continue;
      g_triggerIndex.emplace(trigger.str(), mapping);  // 同一触发键只保留第一条
    }
  }
  g_triggerIndexReady = true;
}

/* ---------------------------------------------------------- 全局键盘钩子 */

namespace {

std::string trimAscii(const std::string& text) {
  size_t start = 0;
  size_t end = text.size();
  while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
  while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
  return text.substr(start, end - start);
}

std::string lowerAscii(const std::string& text) {
  std::string out = text;
  for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// 前台窗口的进程名（去掉 .exe，已转小写）
std::wstring foregroundProcessStem() {
  HWND foreground = GetForegroundWindow();
  if (!foreground) return std::wstring();
  DWORD pid = 0;
  GetWindowThreadProcessId(foreground, &pid);
  if (!pid) return std::wstring();
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return std::wstring();

  wchar_t path[1024] = {0};
  DWORD size = 1024;
  std::wstring name;
  if (QueryFullProcessImageNameW(process, 0, path, &size)) {
    std::wstring full(path);
    size_t slash = full.find_last_of(L"\\/");
    name = slash == std::wstring::npos ? full : full.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos) name = name.substr(0, dot);
  }
  CloseHandle(process);
  for (auto& ch : name) ch = static_cast<wchar_t>(towlower(ch));
  return name;
}

// 配置里是逗号分隔的进程名，空表示不限制；进程名做子串匹配
bool processFilterAllows() {
  if (!g_app) return true;
  std::string filter = g_app->processFilter();
  if (trimAscii(filter).empty()) return true;
  std::wstring current = foregroundProcessStem();
  if (current.empty()) return false;  // 前台进程拿不到就别乱触发

  size_t start = 0;
  while (start <= filter.size()) {
    size_t comma = filter.find(',', start);
    size_t length = (comma == std::string::npos) ? std::string::npos : comma - start;
    std::string piece = trimAscii(filter.substr(start, length));
    if (!piece.empty()) {
      std::wstring want = qy::toWide(lowerAscii(piece));
      if (current.find(want) != std::wstring::npos) return true;
    }
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return false;
}

// 触发键是否要从系统输入里截下来（不让它透传给前台程序）
bool shouldSwallowTrigger(int vk, int modifiers) {
  if (!g_app || !g_app->swallowTriggers()) return false;
  if (vk == VK_F8 || vk == VK_F9) return false;
  if (!processFilterAllows()) return false;
  std::string combo = cl::triggerFromVk(vk, modifiers);
  if (combo.empty()) return false;
  ensureTriggerIndex();
  return g_triggerIndex.find(combo) != g_triggerIndex.end();
}

}  // namespace

LRESULT CALLBACK keyboardProc(int code, WPARAM wParam, LPARAM lParam) {
  if (code == HC_ACTION && g_window) {
    const KBDLLHOOKSTRUCT* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
    if (info && !(info->flags & LLKHF_INJECTED)) {
      bool down = wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN;
      bool up = wParam == WM_KEYUP || wParam == WM_SYSKEYUP;
      if (down) {
        // 按住不放会连续发 KEYDOWN，这里只把第一次当作触发
        if (g_pressedKeys.insert(info->vkCode).second) {
          // 钩子回调跟窗口同一个线程，这里直接读按住集合就能拿到当时的修饰键状态
          int mask = 0;
          for (DWORD held : g_pressedKeys) {
            if (held != info->vkCode) mask |= cl::modifierBitForVk(static_cast<int>(held));
          }
          PostMessageW(g_window, WM_APP_KEYDOWN, info->vkCode, mask);
          // 配置了「拦截触发键」就把原键吃掉，前台程序收不到这个按键。
          // 捕获热键时不拦截，否则用户没法录制
          if (!g_capturing && shouldSwallowTrigger(static_cast<int>(info->vkCode), mask)) {
            return 1;
          }
        }
      } else if (up) {
        g_pressedKeys.erase(info->vkCode);
      }
    }
  }
  return CallNextHookEx(g_keyboardHook, code, wParam, lParam);
}

bool installKeyboardHook() {
  g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, GetModuleHandleW(nullptr), 0);
  if (g_keyboardHook) return true;

  // 钩子装不上时退化成系统热键，至少保住 F8 / F9
  RegisterHotKey(g_window, kHotkeyToggle, 0, VK_F8);
  RegisterHotKey(g_window, kHotkeyStop, 0, VK_F9);
  return false;
}

void endCapture(bool cancelled) {
  if (!g_capturing) return;
  g_capturing = false;
  if (g_window) KillTimer(g_window, kCaptureTimer);
  if (cancelled) pushCaptureCancel();
}

void handleKeyDown(DWORD vk, int modifiers) {
  if (g_capturing) {
    if (vk == VK_ESCAPE) {
      endCapture(true);
      return;
    }
    // 只按了修饰键：继续等真正的按键，避免把 Ctrl 本身绑成触发键
    if (cl::isModifierVk(static_cast<int>(vk))) return;
    std::string name = cl::triggerFromVk(static_cast<int>(vk), modifiers);
    if (!name.empty()) {
      endCapture(false);
      pushCaptureKey(name);
    }
    return;
  }

  if (!g_app || !g_app->hotkeysEnabled()) return;
  // 页面弹出对话框时按键是给输入框用的，不触发热键与映射
  if (g_modalOpen) return;
  // 进程白名单：只在前台是名单内程序时响应
  if (!processFilterAllows()) return;
  if (vk == VK_F8) {
    toggleClicking();
    return;
  }
  if (vk == VK_F9) {
    stopClicking();
    if (g_player) g_player->stop();
    return;
  }

  // 触发键按「组合键」匹配：单键映射仍然只在没有按住修饰键时才触发
  std::string combo = cl::triggerFromVk(static_cast<int>(vk), modifiers);
  if (combo.empty()) return;
  ensureTriggerIndex();
  auto hit = g_triggerIndex.find(combo);
  if (hit != g_triggerIndex.end()) executeMapping(hit->second);
}

/* --------------------------------------------------------------- 开机自启 */

const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValueName = L"Clicker";

std::wstring currentExePath() {
  wchar_t path[MAX_PATH] = {0};
  DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
  return std::wstring(path, length);
}

// 把自启开关落到注册表；用引号包住路径，装在带空格的目录也能启动
bool applyAutostart(bool enabled) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key) !=
      ERROR_SUCCESS) {
    return false;
  }
  bool ok = true;
  if (enabled) {
    const std::wstring command = L"\"" + currentExePath() + L"\"";
    ok = RegSetValueExW(key, kRunValueName, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(command.c_str()),
                        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) ==
         ERROR_SUCCESS;
  } else {
    LONG status = RegDeleteValueW(key, kRunValueName);
    ok = status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
  }
  RegCloseKey(key);
  return ok;
}

/* --------------------------------------------------------------- 请求分发 */

void handleRequest(long long id, const std::string& method, const qy::Json& args) {
  qy::Json result = qy::Json::object();

  if (method == "app:init") {
    result.set("config", g_app->configSnapshot());
    result.set("state", stateJson());
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "config:save-click") {
    if (g_view) g_view->postReply(id, g_app->saveClickSettings(args));
    return;
  }
  if (method == "cursor:pos") {
    POINT cursor{};
    GetCursorPos(&cursor);
    result.set("x", static_cast<double>(cursor.x));
    result.set("y", static_cast<double>(cursor.y));
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "settings:save") {
    qy::Json saved = g_app->saveOptions(args);
    // 自启开关一变就同步注册表，不等下次启动
    if (args.has("autostart")) {
      bool wanted = args.boolAt("autostart", false);
      if (!applyAutostart(wanted)) {
        qy::appendLog(g_app->logsDir(), "app", "autostart registry write failed");
        // 注册表写不进去就把配置回滚，避免界面显示已开启但实际没生效
        g_app->setAutostartFlag(!wanted);
        saved = g_app->configSnapshot();
        saved.set("autostart_error", true);
      }
    }
    invalidateTriggerIndex();
    if (g_view) g_view->postReply(id, saved);
    return;
  }
  if (method == "clicker:start") {
    g_app->saveClickSettings(args);
    qy::Json config = g_app->configSnapshot();
    bool started = g_clicker->start(static_cast<int>(config.numAt("click_interval", 100)),
                                    config.strAt("click_button", "left"),
                                    static_cast<long long>(config.numAt("max_clicks", 0)),
                                    static_cast<int>(config.numAt("click_hold", 0)),
                                    clickTargetFromConfig(config));
    if (started) {
      qy::appendLogF(g_app->logsDir(), "clicker",
                     "start interval=%dms button=%s max=%lld hold=%dms",
                     static_cast<int>(config.numAt("click_interval", 100)),
                     config.strAt("click_button", "left").c_str(),
                     static_cast<long long>(config.numAt("max_clicks", 0)),
                     static_cast<int>(config.numAt("click_hold", 0)));
    }
    result.set("ok", started);
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "clicker:stop") {
    long long count = g_clicker->count();
    bool stopped = g_clicker->stop();
    if (stopped) qy::appendLogF(g_app->logsDir(), "clicker", "stop count=%lld", count);
    result.set("ok", stopped);
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "clicker:state") {
    result.set("running", g_clicker->running());
    result.set("count", static_cast<double>(g_clicker->count()));
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "mappings:save") {
    qy::Json saved = g_app->saveMappings(args);
    invalidateTriggerIndex();
    if (g_view) g_view->postReply(id, saved);
    return;
  }
  if (method == "mapping:test") {
    const qy::Json* mapping = args.find("mapping");
    bool ok = false;
    std::string message;
    if (g_player && g_player->running()) {
      message = "上一段按键还在执行，请稍后再试";
    } else if (mapping) {
      std::vector<cl::KeyStep> steps;
      const qy::Json* sequence = mapping->find("sequence");
      if (sequence) steps = cl::parseSequence(*sequence);
      if (steps.empty()) {
        message = "按键序列为空，无法测试";
      } else {
        ok = g_player->execute(steps, static_cast<int>(mapping->numAt("interval_ms", 50)), 1);
        if (!ok) message = "按键执行未能启动";
      }
    } else {
      message = "没有可测试的映射";
    }
    result.set("ok", ok);
    if (!message.empty()) result.set("message", message);
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "ui:modal") {
    g_modalOpen = args.boolAt("open", false);
    result.set("ok", true);
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "capture:start") {
    g_capturing = true;
    // 捕获超时兜底：忘了按键就把热键和映射还回去
    if (g_window) SetTimer(g_window, kCaptureTimer, kCaptureTimeoutMs, nullptr);
    result.set("ok", true);
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "capture:stop") {
    endCapture(false);
    result.set("ok", true);
    if (g_view) g_view->postReply(id, result);
    return;
  }
  if (method == "win:minimize") {
    if (g_view) g_view->postReply(id, qy::Json(true));
    PostMessageW(g_window, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    return;
  }
  if (method == "win:close") {
    if (g_view) g_view->postReply(id, qy::Json(true));
    PostMessageW(g_window, WM_CLOSE, 0, 0);
    return;
  }
  if (method == "win:drag") {
    if (g_view) g_view->postReply(id, qy::Json(true));
    ReleaseCapture();
    SendMessageW(g_window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return;
  }
  if (method == "app:quit") {
    if (g_view) g_view->postReply(id, qy::Json(true));
    PostMessageW(g_window, WM_CLOSE, 0, 0);
    return;
  }

  result.set("ok", false);
  result.set("message", "未知指令：" + method);
  if (g_view) g_view->postReply(id, result);
}

/* ---------------------------------------------------------------- 窗口过程 */

LRESULT CALLBACK webViewChildProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR, DWORD_PTR) {
  if (message == WM_NCHITTEST && g_window) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    RECT frame{};
    GetWindowRect(g_window, &frame);
    const int border = 6;
    bool left = point.x >= frame.left && point.x < frame.left + border;
    bool right = point.x < frame.right && point.x >= frame.right - border;
    bool top = point.y >= frame.top && point.y < frame.top + border;
    bool bottom = point.y < frame.bottom && point.y >= frame.bottom - border;
    if (top && left) return HTTOPLEFT;
    if (top && right) return HTTOPRIGHT;
    if (bottom && left) return HTBOTTOMLEFT;
    if (bottom && right) return HTBOTTOMRIGHT;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    if (top) return HTTOP;
    if (bottom) return HTBOTTOM;
    return HTCLIENT;
  }
  return DefSubclassProc(window, message, wParam, lParam);
}

void attachChildSubclass() {
  if (!g_view) return;
  static std::set<HWND> visited;

  g_webviewChild = g_view->childWindow();
  if (g_webviewChild && visited.insert(g_webviewChild).second) {
    SetWindowSubclass(g_webviewChild, webViewChildProc, 1, 0);
  }

  EnumChildWindows(
      g_window,
      [](HWND child, LPARAM) -> BOOL {
        if (visited.insert(child).second) {
          SetWindowSubclass(child, webViewChildProc, 1, 0);
        }
        return TRUE;
      },
      0);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_NCCALCSIZE:
      if (wParam == FALSE) break;
      return 0;

    case WM_NCACTIVATE:
      return TRUE;

    case WM_GETMINMAXINFO: {
      MINMAXINFO* info = reinterpret_cast<MINMAXINFO*>(lParam);
      UINT dpi = GetDpiForWindow(window);
      info->ptMinTrackSize.x = MulDiv(kMinWidth, dpi, 96);
      info->ptMinTrackSize.y = MulDiv(kMinHeight, dpi, 96);
      return 0;
    }

    case WM_ERASEBKGND: {
      if (g_accentApplied) return 1;
      RECT rect{};
      GetClientRect(window, &rect);
      HBRUSH brush = CreateSolidBrush(g_fallbackBg);
      FillRect(reinterpret_cast<HDC>(wParam), &rect, brush);
      DeleteObject(brush);
      return 1;
    }

    case WM_SIZE:
      if (g_view) g_view->setBounds(LOWORD(lParam), HIWORD(lParam));
      return 0;

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
      if (g_view) {
        HWND child = g_view->childWindow();
        if (child) {
          SendMessageW(child, message, wParam, lParam);
          return 0;
        }
      }
      break;

    case WM_SETFOCUS:
      if (g_view && IsWindowVisible(window)) g_view->focusWebView();
      break;

    case WM_CLOSE:
      if (g_quitting) break;
      if (!requestQuit()) return 0;
      beginQuit();
      return 0;

    case WM_DESTROY:
      removeTrayIcon();
      g_window = nullptr;
      PostQuitMessage(0);
      return 0;

    case WM_COMMAND:
      switch (LOWORD(wParam)) {
        case ID_TRAY_SHOW:
          showMainWindow();
          return 0;
        case ID_TRAY_TOGGLE:
          toggleClicking();
          return 0;
        case ID_TRAY_QUIT:
          PostMessageW(window, WM_CLOSE, 0, 0);
          return 0;
        default:
          break;
      }
      break;

    case WM_HOTKEY:
      if (wParam == kHotkeyToggle) {
        toggleClicking();
        return 0;
      }
      if (wParam == kHotkeyStop) {
        stopClicking();
        if (g_player) g_player->stop();
        return 0;
      }
      break;

    case WM_APP_SHOW:
      showMainWindow();
      return 0;

    case WM_APP_TRAY:
      if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == WM_LBUTTONDBLCLK) {
        showMainWindow();
      } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
        showTrayMenu();
      }
      return 0;

    case WM_APP_KEYDOWN:
      handleKeyDown(static_cast<DWORD>(wParam), static_cast<int>(lParam));
      return 0;

    case cl::kWebViewReloadMessage:
      // 渲染进程崩溃后重建页面，避免只剩白窗而连点还在跑
      if (g_view) g_view->reload();
      return 0;

    case WM_APP_WARN: {
      // 工作线程不能直接碰 WebView2，转成字符串交给 UI 线程再推送
      std::wstring* text = reinterpret_cast<std::wstring*>(lParam);
      if (text) {
        pushInputWarning(qy::toUtf8(*text));
        qy::appendLog(qy::exeDir(), "input", qy::toUtf8(*text));
        delete text;
      }
      return 0;
    }

    case WM_APP_CLICK_STATUS: {
      const char* state = "stopped";
      if (wParam == 1) state = "running";
      else if (wParam == 2) {
        state = "completed";
        if (g_app) qy::appendLogF(g_app->logsDir(), "clicker", "completed count=%lld",
                                  static_cast<long long>(lParam));
      }
      pushClickStatus(state, static_cast<long long>(lParam));
      return 0;
    }

    case WM_APP_PLAYER_DONE:
      if (g_view && g_window) g_view->postEvent("player:done", qy::Json::object());
      return 0;

    case WM_TIMER:
      if (wParam == kAttachTimer) {
        attachChildSubclass();
        ++g_attachTries;
        if ((g_view && g_view->childWindow()) || g_attachTries >= kAttachTriesLimit) {
          KillTimer(window, kAttachTimer);
        }
        return 0;
      }
      if (wParam == kCaptureTimer) {
        // 捕获超时：把热键和映射还回去，避免“忘了按键”导致全局按键失灵
        endCapture(true);
        return 0;
      }
      break;

    default:
      break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

/* -------------------------------------------------------------- 创建窗口 */

HWND createMainWindow(HINSTANCE instance) {
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = nullptr;
  windowClass.lpszClassName = cl::kWindowClass;
  RegisterClassExW(&windowClass);

  UINT dpi = GetDpiForSystem();
  int width = MulDiv(kDefaultWidth, dpi, 96);
  int height = MulDiv(kDefaultHeight, dpi, 96);
  int x = 0;
  int y = 0;
  bool placed = false;

  if (g_app) {
    qy::Json config = g_app->configSnapshot();
    const qy::Json* position = config.find("window_position");
    const qy::Json* size = config.find("window_size");
    if (position && position->isArray() && position->items().size() >= 2) {
      x = static_cast<int>(position->items()[0].num());
      y = static_cast<int>(position->items()[1].num());
      placed = true;
    }
    if (size && size->isArray() && size->items().size() >= 2) {
      width = static_cast<int>(size->items()[0].num());
      height = static_cast<int>(size->items()[1].num());
    }
  }
  if (width < MulDiv(kMinWidth, dpi, 96)) width = MulDiv(kMinWidth, dpi, 96);
  if (height < MulDiv(kMinHeight, dpi, 96)) height = MulDiv(kMinHeight, dpi, 96);

  // 用光标所在的显示器（或窗口中心所在显示器）计算工作区，副屏窗口不会被搬回主屏
  POINT probe{};
  if (placed) {
    probe.x = x + width / 2;
    probe.y = y + height / 2;
  } else if (!GetCursorPos(&probe)) {
    probe.x = 0;
    probe.y = 0;
  }
  RECT workArea{};
  MONITORINFO monitorInfo{};
  monitorInfo.cbSize = sizeof(monitorInfo);
  if (GetMonitorInfoW(MonitorFromPoint(probe, MONITOR_DEFAULTTONEAREST), &monitorInfo)) {
    workArea = monitorInfo.rcWork;
  } else {
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
  }
  int areaWidth = workArea.right - workArea.left;
  int areaHeight = workArea.bottom - workArea.top;
  if (areaWidth > 0 && width > areaWidth) width = areaWidth;
  if (areaHeight > 0 && height > areaHeight) height = areaHeight;
  if (!placed) {
    x = workArea.left + (areaWidth - width) / 2;
    y = workArea.top + (areaHeight - height) / 2;
  } else {
    // 显示器拔插后旧坐标可能落在屏幕外，夹回所在显示器的工作区
    if (x < workArea.left - 50 || x > workArea.right - 100) {
      x = workArea.left + (areaWidth - width) / 2;
    }
    if (y < workArea.top - 50 || y > workArea.bottom - 60) {
      y = workArea.top + (areaHeight - height) / 2;
    }
  }

  HWND window = CreateWindowExW(0, cl::kWindowClass, L"鼠标连点器",
                                WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN, x, y, width, height,
                                nullptr, nullptr, instance, nullptr);
  if (!window) return nullptr;

  applyBackdrop(window);
  HICON icon = trayIconHandle();
  if (icon) {
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
  }
  return window;
}

std::string buildBootScript() {
  qy::Json boot = qy::Json::object();
  boot.set("config", g_app->configSnapshot());
  boot.set("state", stateJson());
  return "window.__clBoot=" + boot.dump(0) + ";";
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  g_instance = instance;

  typedef BOOL(WINAPI * SetDpiAwarenessFn)(HANDLE);
  if (auto setDpi = reinterpret_cast<SetDpiAwarenessFn>(
          GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
    setDpi(reinterpret_cast<HANDLE>(-4));  // PER_MONITOR_AWARE_V2
  } else {
    SetProcessDPIAware();
  }

  if (FAILED(OleInitialize(nullptr))) return 1;

  // 标准用户可能建不了 Global 对象，失败就退到 Local，避免直接放弃单实例检查而双开
  g_singleMutex = CreateMutexW(nullptr, TRUE, L"Global\\QingYan.Clicker.Mutex");
  DWORD mutexError = g_singleMutex ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
  if (!g_singleMutex) {
    g_singleMutex = CreateMutexW(nullptr, TRUE, L"Local\\QingYan.Clicker.Mutex");
    mutexError = g_singleMutex ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
  }
  if (g_singleMutex && mutexError == ERROR_ALREADY_EXISTS) {
    if (HWND existing = findClickerWindow()) {
      PostMessageW(existing, WM_APP_SHOW, 0, 0);
    }
    if (g_singleMutex) CloseHandle(g_singleMutex);
    return 0;
  }

  g_app = std::make_unique<cl::App>();
  std::wstring error;
  if (!g_app->init(&error)) {
    MessageBoxW(nullptr, error.empty() ? L"数据目录初始化失败" : error.c_str(), L"连点器",
                MB_ICONERROR);
    return 1;
  }
  qy::appendLog(g_app->logsDir(), "app", "start native build, dataDir=" + qy::toUtf8(g_app->dataDir()));

  g_clicker = std::make_unique<cl::MouseClicker>();
  g_clicker->setStatusCallback([](const std::string& state, long long count) {
    WPARAM flag = 0;
    if (state == "running") flag = 1;
    else if (state == "completed") flag = 2;
    PostMessageW(g_window, WM_APP_CLICK_STATUS, flag, static_cast<LPARAM>(count));
  });

  g_player = std::make_unique<cl::KeyboardPlayer>();
  g_player->setDoneCallback([]() { PostMessageW(g_window, WM_APP_PLAYER_DONE, 0, 0); });

  g_window = createMainWindow(instance);
  if (!g_window) return 1;

  // 工作线程只发消息，WebView2 的推送统一回 UI 线程执行
  auto pushWarning = [](const std::string& text) {
    PostMessageW(g_window, WM_APP_WARN, 0,
                 reinterpret_cast<LPARAM>(new std::wstring(qy::toWide(text))));
  };
  g_clicker->setWarningCallback(pushWarning);
  g_player->setWarningCallback(pushWarning);

  ShowWindow(g_window, SW_SHOWNORMAL);
  UpdateWindow(g_window);

  addTrayIcon();
  installKeyboardHook();
  // 配置说开机自启就校验一次注册表（换过 exe 路径时能自愈）
  if (g_app && g_app->autostart()) applyAutostart(true);

  g_view = std::make_unique<cl::WebViewHost>();
  g_view->setRequestHandler(handleRequest);
  if (!g_view->start(g_window, g_app->pageDir(), g_app->cacheDir(),
                     qy::toWide(buildBootScript()), &error)) {
    MessageBoxW(g_window, error.empty() ? L"WebView2 初始化失败" : error.c_str(), L"连点器",
                MB_ICONERROR);
  }

  RECT client{};
  GetClientRect(g_window, &client);
  g_view->setBounds(client.right - client.left, client.bottom - client.top);

  // WebView2 子窗口要等控制器创建完成后才存在，用定时器反复尝试挂接边框命中测试，
  // 避免后台线程去读 g_view / g_window（退出时会和主线程抢同一批指针）
  SetTimer(g_window, kAttachTimer, 100, nullptr);

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  if (g_clicker) g_clicker->stop();
  if (g_player) g_player->stop();
  if (g_keyboardHook) {
    UnhookWindowsHookEx(g_keyboardHook);
    g_keyboardHook = nullptr;
  }
  if (g_window) {
    UnregisterHotKey(g_window, kHotkeyToggle);
    UnregisterHotKey(g_window, kHotkeyStop);
  }
  if (g_view) g_view->stop();
  g_view.reset();
  g_app.reset();
  if (g_trayIcon) DestroyIcon(g_trayIcon);
  if (g_singleMutex) CloseHandle(g_singleMutex);
  OleUninitialize();
  return 0;
}
