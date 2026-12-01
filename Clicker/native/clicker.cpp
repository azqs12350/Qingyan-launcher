#include "clicker.h"

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "util.h"

namespace cl {

const wchar_t* const kAppName = L"连点器";
const wchar_t* const kWindowClass = L"QingYanClickerWindow";
const wchar_t* const kPageHost = L"cl.clicker.local";

namespace {

struct SpecialKey {
  const char* name;
  int vk;
};

const SpecialKey kSpecialKeys[] = {
    {"ctrl", VK_CONTROL},     {"control", VK_CONTROL}, {"shift", VK_SHIFT},
    {"alt", VK_MENU},         {"tab", VK_TAB},         {"enter", VK_RETURN},
    {"return", VK_RETURN},    {"esc", VK_ESCAPE},       {"escape", VK_ESCAPE},
    {"space", VK_SPACE},      {"backspace", VK_BACK},   {"delete", VK_DELETE},
    {"del", VK_DELETE},       {"insert", VK_INSERT},    {"home", VK_HOME},
    {"end", VK_END},          {"pageup", VK_PRIOR},     {"page_up", VK_PRIOR},
    {"pagedown", VK_NEXT},    {"page_down", VK_NEXT},   {"up", VK_UP},
    {"down", VK_DOWN},        {"left", VK_LEFT},        {"right", VK_RIGHT},
    {"capslock", VK_CAPITAL}, {"caps_lock", VK_CAPITAL}, {"numlock", VK_NUMLOCK},
    {"num_lock", VK_NUMLOCK}, {"scrolllock", VK_SCROLL}, {"scroll_lock", VK_SCROLL},
    {"printscreen", VK_SNAPSHOT}, {"print_screen", VK_SNAPSHOT}, {"prtsc", VK_SNAPSHOT},
    {"pause", VK_PAUSE},      {"win", VK_LWIN},         {"super", VK_LWIN},
    {"menu", VK_APPS},        {"apps", VK_APPS},
    // 旧版 Python 用 pynput 的左右修饰键名，迁移过来的配置要能继续触发
    {"ctrll", VK_CONTROL},    {"ctrl_l", VK_CONTROL},   {"ctrlleft", VK_CONTROL},
    {"ctrlr", VK_CONTROL},    {"ctrl_r", VK_CONTROL},   {"ctrlright", VK_CONTROL},
    {"shiftl", VK_SHIFT},     {"shift_l", VK_SHIFT},    {"shift_r", VK_SHIFT},
    {"shiftr", VK_SHIFT},     {"shiftleft", VK_SHIFT},  {"shiftright", VK_SHIFT},
    {"altl", VK_MENU},        {"alt_l", VK_MENU},       {"altr", VK_MENU},
    {"alt_r", VK_MENU},       {"altleft", VK_MENU},     {"altright", VK_MENU},
    {"altgr", VK_MENU},       {"alt_gr", VK_MENU},
    {"cmd", VK_LWIN},         {"cmd_l", VK_LWIN},       {"cmd_r", VK_LWIN},
    {"win_l", VK_LWIN},       {"win_r", VK_RWIN},       {"meta", VK_LWIN},
    {"super_l", VK_LWIN},     {"super_r", VK_RWIN},     {"lwin", VK_LWIN},
    {"rwin", VK_RWIN},
};

std::string lowerCopy(const std::string& text) {
  std::string out = text;
  for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string trimCopy(const std::string& text) {
  size_t start = 0;
  size_t end = text.size();
  while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
  while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
  return text.substr(start, end - start);
}

void sendKeyEvent(int vk, bool down) {
  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = static_cast<WORD>(vk);
  input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC));
  input.ki.dwFlags = 0;
  if (isExtendedKey(vk)) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  if (!down) input.ki.dwFlags |= KEYEVENTF_KEYUP;
  SendInput(1, &input, sizeof(INPUT));
}

bool sendStepNeedsShift(const std::string& name) {
  std::string key = lowerCopy(trimCopy(name));
  if (key.size() != 1) return false;
  short scan = VkKeyScanW(static_cast<wchar_t>(static_cast<unsigned char>(key[0])));
  if (scan == -1) return false;
  return ((scan >> 8) & 1) != 0;
}

void sendStep(const KeyStep& step) {
  for (int vk : step.keys) sendKeyEvent(vk, true);
  for (auto it = step.keys.rbegin(); it != step.keys.rend(); ++it) sendKeyEvent(*it, false);
}

void sendMouseButton(DWORD flag) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = flag;
  SendInput(1, &input, sizeof(INPUT));
}

bool isKnownButton(const std::string& button) {
  return button == "left" || button == "right" || button == "middle";
}

}  // namespace

/* ------------------------------------------------------------ 按键名映射 */

bool isExtendedKey(int vk) {
  switch (vk) {
    case VK_INSERT:
    case VK_DELETE:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_UP:
    case VK_DOWN:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_NUMLOCK:
    case VK_SNAPSHOT:
    case VK_DIVIDE:
    case VK_RCONTROL:
    case VK_RMENU:
      return true;
    default:
      return false;
  }
}

std::string keyNameFromVk(DWORD vk) {
  if (vk >= VK_F1 && vk <= VK_F24) {
    return "f" + std::to_string(vk - VK_F1 + 1);
  }
  switch (vk) {
    case VK_SPACE: return "space";
    case VK_RETURN: return "enter";
    case VK_ESCAPE: return "esc";
    case VK_TAB: return "tab";
    case VK_BACK: return "backspace";
    case VK_DELETE: return "delete";
    case VK_INSERT: return "insert";
    case VK_HOME: return "home";
    case VK_END: return "end";
    case VK_PRIOR: return "pageup";
    case VK_NEXT: return "pagedown";
    case VK_UP: return "up";
    case VK_DOWN: return "down";
    case VK_LEFT: return "left";
    case VK_RIGHT: return "right";
    case VK_CAPITAL: return "capslock";
    case VK_NUMLOCK: return "numlock";
    case VK_SCROLL: return "scrolllock";
    case VK_SNAPSHOT: return "printscreen";
    case VK_PAUSE: return "pause";
    case VK_CONTROL: return "ctrl";
    case VK_SHIFT: return "shift";
    case VK_MENU: return "alt";
    // 低级键盘钩子报的是左右修饰键的专用 VK，不归一回它们就捕获不到 Ctrl/Shift/Alt
    case VK_LCONTROL:
    case VK_RCONTROL: return "ctrl";
    case VK_LSHIFT:
    case VK_RSHIFT: return "shift";
    case VK_LMENU:
    case VK_RMENU: return "alt";
    case VK_LWIN:
    case VK_RWIN: return "win";
    case VK_APPS: return "menu";
    default: break;
  }

  if (vk >= 'A' && vk <= 'Z') {
    return std::string(1, static_cast<char>('a' + (vk - 'A')));
  }
  if (vk >= '0' && vk <= '9') {
    return std::string(1, static_cast<char>('0' + (vk - '0')));
  }
  if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
    return std::string(1, static_cast<char>('0' + (vk - VK_NUMPAD0)));
  }

  // 其余 OEM 符号：直接问系统要字符（小写、只接受可打印 ASCII）
  wchar_t ch = static_cast<wchar_t>(MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0xFFFF);
  if (ch >= 0x20 && ch < 0x7F) {
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return std::string(1, c);
  }
  return std::string();
}

int vkFromKeyName(const std::string& name) {
  std::string key = lowerCopy(trimCopy(name));
  if (key.empty()) return 0;

  for (const auto& entry : kSpecialKeys) {
    if (key == entry.name) return entry.vk;
  }
  if (key.size() >= 2 && key[0] == 'f') {
    int number = std::atoi(key.c_str() + 1);
    if (number >= 1 && number <= 24) return VK_F1 + number - 1;
  }
  if (key.size() == 1) {
    unsigned char c = static_cast<unsigned char>(key[0]);
    if (std::isalnum(c) || c >= 0x21) {
      short scan = VkKeyScanW(static_cast<wchar_t>(c));
      if (scan != -1) return static_cast<int>(scan & 0xFF);
    }
  }
  return 0;
}

std::string canonicalKeyName(const std::string& name) {
  std::string key = lowerCopy(trimCopy(name));
  if (key.empty()) return key;
  // 单字符（含符号）要保留原样，否则 "!" 会被规范化成 "1"
  if (key.size() == 1) return key;
  int vk = vkFromKeyName(key);
  if (!vk) return key;
  std::string canonical = keyNameFromVk(static_cast<DWORD>(vk));
  return canonical.empty() ? key : canonical;
}

std::string keyStepText(const KeyStep& step) {
  std::string text;
  for (size_t i = 0; i < step.keys.size(); ++i) {
    if (i) text += "+";
    text += keyNameFromVk(static_cast<DWORD>(step.keys[i]));
  }
  return text;
}

std::vector<KeyStep> parseSequence(const Json& sequence) {
  std::vector<KeyStep> steps;

  auto appendCombo = [&steps](const std::vector<std::string>& names) {
    KeyStep step;
    for (const auto& name : names) {
      std::string key = canonicalKeyName(name);
      int vk = vkFromKeyName(key);
      if (!vk) continue;
      // 需要 Shift 的符号（! ? + 等）：VkKeyScanW 只给 VK，不会带 Shift，
      // 这里补一个 Shift 按下，否则实际打出的是按键位上的另一个字符
      if (sendStepNeedsShift(key)) {
        bool hasShift = false;
        for (int existing : step.keys) {
          if (existing == VK_SHIFT || existing == VK_LSHIFT) hasShift = true;
        }
        if (!hasShift) step.keys.push_back(VK_SHIFT);
      }
      step.keys.push_back(vk);
    }
    if (!step.keys.empty()) steps.push_back(std::move(step));
  };

  if (sequence.isArray()) {
    for (const auto& item : sequence.items()) {
      if (item.isArray()) {
        std::vector<std::string> names;
        for (const auto& key : item.items()) {
          if (key.isString()) names.push_back(key.str());
        }
        appendCombo(names);
      } else if (item.isString()) {
        appendCombo({item.str()});
      }
    }
    return steps;
  }

  if (!sequence.isString()) return steps;

  std::string text = sequence.str();
  // 中文输入法下容易打出全角逗号 / 加号，统一成半角
  std::string cleaned;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text.compare(i, 3, "，") == 0) {
      cleaned.push_back(',');
      i += 2;
    } else if (text.compare(i, 3, "＋") == 0) {
      cleaned.push_back('+');
      i += 2;
    } else {
      cleaned.push_back(text[i]);
    }
  }

  std::vector<std::string> chunks;
  std::string buffer;
  for (char c : cleaned) {
    if (c == ',') {
      if (!buffer.empty()) chunks.push_back(buffer);
      buffer.clear();
    } else {
      buffer.push_back(c);
    }
  }
  if (!buffer.empty()) chunks.push_back(buffer);

  for (const auto& chunk : chunks) {
    if (chunk.find('+') != std::string::npos) {
      std::vector<std::string> names;
      std::string part;
      for (char c : chunk) {
        if (c == '+') {
          if (!trimCopy(part).empty()) names.push_back(trimCopy(part));
          part.clear();
        } else {
          part.push_back(c);
        }
      }
      if (!trimCopy(part).empty()) names.push_back(trimCopy(part));
      appendCombo(names);
    } else {
      appendCombo({chunk});
    }
  }
  return steps;
}

/* -------------------------------------------------------------- 鼠标连点 */

MouseClicker::~MouseClicker() { stop(); }

void MouseClicker::report(const std::string& state, long long count) {
  if (status_) status_(state, count);
}

bool MouseClicker::start(int intervalMs, const std::string& button, long long maxClicks) {
  if (running_.load()) return false;
  if (thread_.joinable()) thread_.join();

  DWORD downFlag = MOUSEEVENTF_LEFTDOWN;
  DWORD upFlag = MOUSEEVENTF_LEFTUP;
  if (button == "right") {
    downFlag = MOUSEEVENTF_RIGHTDOWN;
    upFlag = MOUSEEVENTF_RIGHTUP;
  } else if (button == "middle") {
    downFlag = MOUSEEVENTF_MIDDLEDOWN;
    upFlag = MOUSEEVENTF_MIDDLEUP;
  }

  stopping_.store(false);
  count_.store(0);
  running_.store(true);
  if (intervalMs < 10) intervalMs = 10;
  if (intervalMs > 60000) intervalMs = 60000;
  thread_ = std::thread(&MouseClicker::loop, this, intervalMs, downFlag, upFlag, maxClicks);
  return true;
}

bool MouseClicker::stop() {
  if (!running_.load()) {
    if (thread_.joinable()) thread_.join();
    return false;
  }
  stopping_.store(true);
  signal_.notify_all();
  if (thread_.joinable()) thread_.join();
  running_.store(false);
  report("stopped", count_.load());
  return true;
}

void MouseClicker::loop(int intervalMs, DWORD downFlag, DWORD upFlag, long long maxClicks) {
  bool completed = false;
  long long lastReportAt = 0;
  auto now = []() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  };
  lastReportAt = now();

  while (!stopping_.load()) {
    if (maxClicks > 0 && count_.load() >= maxClicks) {
      completed = true;
      break;
    }

    sendMouseButton(downFlag);
    sendMouseButton(upFlag);
    long long count = count_.fetch_add(1) + 1;

    // 每 10ms 一次的连点没必要每次都刷新界面，按时间节流但不丢最终次数
    long long stamp = now();
    if (count <= 1 || stamp - lastReportAt >= 100 ||
        (maxClicks > 0 && count >= maxClicks)) {
      lastReportAt = stamp;
      report("running", count);
    }

    std::unique_lock<std::mutex> lock(mutex_);
    signal_.wait_for(lock, std::chrono::milliseconds(intervalMs),
                     [this]() { return stopping_.load(); });
  }

  running_.store(false);
  if (completed) report("completed", count_.load());
}

/* ----------------------------------------------------------- 按键序列执行 */

KeyboardPlayer::~KeyboardPlayer() { stop(); }

bool KeyboardPlayer::execute(const std::vector<KeyStep>& steps, int intervalMs, int repeat) {
  if (running_.load() || steps.empty()) return false;
  if (thread_.joinable()) thread_.join();

  stopping_.store(false);
  running_.store(true);
  thread_ = std::thread(&KeyboardPlayer::loop, this, steps, intervalMs, repeat);
  return true;
}

void KeyboardPlayer::loop(std::vector<KeyStep> steps, int intervalMs, int repeat) {
  if (intervalMs < 10) intervalMs = 10;
  long long completedRounds = 0;
  bool completed = false;

  while (!stopping_.load()) {
    if (repeat > 0 && completedRounds >= repeat) {
      completed = true;
      break;
    }
    for (const auto& step : steps) {
      if (stopping_.load()) break;
      sendStep(step);
      std::unique_lock<std::mutex> lock(mutex_);
      signal_.wait_for(lock, std::chrono::milliseconds(intervalMs),
                       [this]() { return stopping_.load(); });
    }
    ++completedRounds;
  }

  running_.store(false);
  // F9 紧急停止也会走到这里，只有真正跑完才提示“执行完毕”
  if (completed && done_) done_();
}

void KeyboardPlayer::stop() {
  if (!running_.load()) {
    if (thread_.joinable()) thread_.join();
    return;
  }
  stopping_.store(true);
  signal_.notify_all();
  if (thread_.joinable()) thread_.join();
  running_.store(false);
}

/* ------------------------------------------------------------------ 数据层 */

namespace {

Json defaultConfig() {
  Json config = Json::object();
  config.set("click_interval", 100);
  config.set("click_button", "left");
  config.set("max_clicks", 0);
  config.set("hotkey_enabled", true);
  config.set("key_mappings", Json::array());
  return config;
}

Json sanitizeMapping(const Json& raw) {
  Json mapping = Json::object();
  if (!raw.isObject()) return mapping;

  Json triggers = Json::array();
  if (raw.has("triggers")) {
    const Json* list = raw.find("triggers");
    if (list && list->isArray()) {
      for (const auto& item : list->items()) {
        if (item.isString() && !trimCopy(item.str()).empty()) {
          triggers.push(canonicalKeyName(item.str()));
        }
      }
    }
  }
  mapping.set("triggers", triggers);

  Json sequence = Json::array();
  if (raw.has("sequence")) {
    const Json* seq = raw.find("sequence");
    if (seq && seq->isArray()) {
      for (const auto& item : seq->items()) {
        if (item.isArray()) {
          Json combo = Json::array();
          for (const auto& key : item.items()) {
            if (key.isString() && !trimCopy(key.str()).empty()) {
              combo.push(canonicalKeyName(key.str()));
            }
          }
          if (!combo.items().empty()) sequence.push(combo);
        } else if (item.isString() && !trimCopy(item.str()).empty()) {
          sequence.push(canonicalKeyName(item.str()));
        }
      }
    } else if (seq && seq->isString()) {
      auto steps = parseSequence(*seq);
      for (const auto& step : steps) {
        if (step.keys.size() > 1) {
          Json combo = Json::array();
          for (int vk : step.keys) combo.push(keyNameFromVk(static_cast<DWORD>(vk)));
          sequence.push(combo);
        } else if (step.keys.size() == 1) {
          sequence.push(keyNameFromVk(static_cast<DWORD>(step.keys[0])));
        }
      }
    }
  }
  mapping.set("sequence", sequence);

  if (!sequence.items().empty() && !triggers.items().empty()) {
    // 配置可能被手工改过，间隔/循环次数必须钳制，否则线程会长时间卡在等待里
    double interval = std::round(raw.numAt("interval_ms", 50));
    if (interval < 10) interval = 10;
    if (interval > 5000) interval = 5000;
    mapping.set("interval_ms", interval);
    double repeat = std::round(raw.numAt("repeat", 0));
    if (repeat < 0) repeat = 0;
    if (repeat > 10000) repeat = 10000;
    mapping.set("repeat", repeat);
    mapping.set("enabled", raw.boolAt("enabled", true));
  } else {
    mapping.set("enabled", false);
  }
  return mapping;
}

}  // namespace

bool App::init(std::wstring* error) {
  appRoot_ = qy::parentDir(qy::exeDir());
  dataDir_ = qy::joinPath(qy::appDataDir(), L"Clicker");
  if (!qy::ensureDir(dataDir_)) {
    if (error) *error = L"无法创建数据目录：" + dataDir_;
    return false;
  }

  std::wstring configFile = qy::joinPath(dataDir_, L"config.json");
  Json loaded;
  if (qy::fileExists(configFile)) {
    bool ok = false;
    loaded = Json::parse(qy::readTextFile(configFile), &ok);
    if (!ok || !loaded.isObject()) loaded = Json();
  }

  // 旧版 Python 把 config.json 写在程序目录，首次升级时自动接管
  if (loaded.isNull()) {
    std::wstring legacy = qy::joinPath(appRoot_, L"config.json");
    if (qy::fileExists(legacy)) {
      bool ok = false;
      Json candidate = Json::parse(qy::readTextFile(legacy), &ok);
      if (ok && candidate.isObject()) loaded = candidate;
    }
  }

  config_ = normalizeConfig(loaded);
  writeConfigLocked();
  qy::appendLog(logsDir(), "app", "config loaded from " + qy::toUtf8(configFile));
  return true;
}

Json App::normalizeConfig(const Json& raw) {
  Json config = defaultConfig();
  if (!raw.isObject()) return config;

  double interval = raw.numAt("click_interval", 100);
  if (interval < 10) interval = 10;
  if (interval > 10000) interval = 10000;
  config.set("click_interval", std::round(interval));

  std::string button = lowerCopy(raw.strAt("click_button", "left"));
  config.set("click_button", isKnownButton(button) ? button : "left");

  double maxClicks = raw.numAt("max_clicks", 0);
  if (maxClicks < 0) maxClicks = 0;
  if (maxClicks > 1000000) maxClicks = 1000000;
  config.set("max_clicks", std::round(maxClicks));
  config.set("hotkey_enabled", raw.boolAt("hotkey_enabled", true));

  if (raw.has("window_position")) {
    const Json* position = raw.find("window_position");
    if (position && position->isArray() && position->items().size() >= 2) {
      config.set("window_position", *position);
    }
  }
  if (raw.has("window_size")) {
    const Json* size = raw.find("window_size");
    if (size && size->isArray() && size->items().size() >= 2) {
      config.set("window_size", *size);
    }
  }

  Json mappings = Json::array();
  const Json* source = raw.find("key_mappings");
  if (source && source->isArray()) {
    for (const auto& item : source->items()) {
      Json mapping = sanitizeMapping(item);
      if (!mapping.find("triggers")->items().empty() &&
          !mapping.find("sequence")->items().empty()) {
        mappings.push(mapping);
      }
    }
  } else if (source && source->isObject()) {
    // 旧格式：{"1": {"sequence": [...], ...}} → 键名即触发键
    for (const auto& pair : source->members()) {
      Json item = pair.second.isObject() ? pair.second : Json::object();
      Json triggers = Json::array();
      triggers.push(canonicalKeyName(pair.first));
      item.set("triggers", triggers);
      Json mapping = sanitizeMapping(item);
      if (!mapping.find("sequence")->items().empty()) mappings.push(mapping);
    }
  }
  config.set("key_mappings", mappings);
  return config;
}

Json App::readConfigFile() {
  std::wstring file = qy::joinPath(dataDir_, L"config.json");
  bool ok = false;
  Json parsed = Json::parse(qy::readTextFile(file), &ok);
  return ok && parsed.isObject() ? parsed : Json();
}

void App::writeConfigLocked() {
  qy::writeTextFile(qy::joinPath(dataDir_, L"config.json"), config_.dump(4) + "\n");
}

std::wstring App::logsDir() const { return qy::joinPath(dataDir_, L"logs"); }

std::wstring App::pageDir() const { return qy::joinPath(appRoot_, L"src"); }

std::wstring App::cacheDir() const { return qy::joinPath(dataDir_, L"WebView2"); }

Json App::configSnapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_;
}

Json App::mappings() const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Json* list = config_.find("key_mappings");
  return list ? *list : Json::array();
}

bool App::hotkeysEnabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_.boolAt("hotkey_enabled", true);
}

Json App::saveClickSettings(const Json& payload) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    double interval = payload.numAt("intervalMs", config_.numAt("click_interval", 100));
    if (interval < 10) interval = 10;
    if (interval > 10000) interval = 10000;
    config_.set("click_interval", std::round(interval));

    std::string button = lowerCopy(payload.strAt("button", config_.strAt("click_button", "left")));
    config_.set("click_button", isKnownButton(button) ? button : "left");

    double maxClicks = payload.numAt("maxClicks", config_.numAt("max_clicks", 0));
    if (maxClicks < 0) maxClicks = 0;
    if (maxClicks > 1000000) maxClicks = 1000000;
    config_.set("max_clicks", std::round(maxClicks));
    writeConfigLocked();
  }

  Json result = Json::object();
  result.set("ok", true);
  result.set("config", configSnapshot());
  return result;
}

Json App::saveMappings(const Json& payload) {
  Json list = Json::array();
  const Json* source = payload.find("mappings");
  if (source && source->isArray()) {
    for (const auto& item : source->items()) {
      Json mapping = sanitizeMapping(item);
      if (!mapping.find("triggers")->items().empty() &&
          !mapping.find("sequence")->items().empty()) {
        list.push(mapping);
      }
    }
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.set("key_mappings", list);
    writeConfigLocked();
  }

  Json result = Json::object();
  result.set("ok", true);
  result.set("mappings", list);
  return result;
}

void App::saveWindowPlacement(int x, int y, int width, int height) {
  std::lock_guard<std::mutex> lock(mutex_);
  Json position = Json::array();
  position.push(x);
  position.push(y);
  config_.set("window_position", position);
  Json size = Json::array();
  size.push(width);
  size.push(height);
  config_.set("window_size", size);
  writeConfigLocked();
}

}  // namespace cl
