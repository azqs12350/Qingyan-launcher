# 清砚 · 桌面工具箱

清砚是一个 **C++ + WebView2** 的**毛玻璃风格桌面启动器**，把常用的系统清理、维护、下载、记录类小工具聚合到一个窗口里统一管理、统一启动，并附带托盘常驻、图标自定义、多套主题和全局搜索。

启动器本身是原生 Win32 程序（无边框窗口 + 系统亚克力背板），界面沿用原来的 HTML/CSS 毛玻璃视觉，通过 WebView2 渲染，前端与 C++ 之间走自研 JSON-RPC 桥接。原先的 Electron 主进程（`src/main.js`、`src/preload.js`）已退役，可从 git 历史取回。

## 内置工具

| 工具 | 目录 | 说明 | 技术栈 |
| --- | --- | --- | --- |
| 星页 | `StarPage` | 毛玻璃风格 Markdown 记事本，支持 KaTeX 公式、代码高亮、模糊搜索 | C++ + WebView2 |
| 清匣 | `Cleaner` | 空间清理：目录体积扫描 + 分类清理 | C++ 自绘（纯 Win32，无运行时依赖） |
| 连点器 | `Clicker` | 鼠标连点 + 键盘映射，F8/F9 全局热键 | C++ + WebView2 |
| 重复检测 | `Dedupe` | 图片 / 视频 / 重复文件 / 空文件夹扫描去重，pHash + MD5 + Media Foundation 取帧，全 C++ 实现 | C++ + WebView2 |
| 内存清理 | `MemClean` | 一键释放运行内存 | C++ + WebView2 |
| 系统优化 | `Optimize` | 重装脚本合集，支持按模块 id 静默执行 | C++ 自绘（纯 Win32） |
| 监控器 | `Monitor` | 系统状态监控 | C++ + GDI+ |
| 视频下载器 | `video` | 视频下载（含 Cookie 导入），界面原生 C++ | C++ 自绘 + `tools\yt-dlp.exe` + Playwright 解析 |

## 外接工具（`extern/`，不入库）

Motrix 下载器、GeZi 下载器、CPU-Z、Optimizer Duck、QuickMemoryTestOK、ClearTools、疏窗文件管理器。启动器会自动扫描 `extern/` 并按文件名登记为「外部」条目，打包时通过 `extraResources` 一并带入。

## 目录结构

```
综合软件C++/
├─ src/              # C++ 启动器源码 + 前端资源
│  ├─ main.cpp       # Win32 窗口 / 托盘 / 单实例 / 拖放 / 消息循环
│  ├─ launcher.*     # 数据层：条目增删改、设置、启动链路、内存清理、图标
│  ├─ webview_host.* # WebView2 宿主（环境、控制器、消息通道、脚本注入）
│  ├─ util.*         # 路径 / UTF-8 / 文件 / 日志 / PNG / 图标提取 / 进程
│  ├─ json.h         # 自研 JSON
│  ├─ bridge.js      # 注入到页面的 window.qingyan 桥
│  └─ renderer/      # index.html / styles.css / app.js（原界面，改动极小）
├─ bin/              # 构建产物：QingYan.exe + WebView2Loader.dll
├─ StarPage/         # 星页记事本（原生 C++ 版）
│  ├─ src/           # 页面：index.html / styles.css / renderer.js / markdown.js / bridge.js
│  ├─ native/        # 宿主：main.cpp / store.cpp / cloud.cpp / webview_host.*
│  ├─ bin/           # 构建产物：StarPage.exe + WebView2Loader.dll
│  └─ 启动.bat       # 直接拉起 bin\StarPage.exe
├─ Cleaner/          # 清匣 · 空间清理（原生 C++ 自绘，纯 Win32）
│  ├─ native/        # 源码：main.cpp / pages.cpp / controls.cpp / backend.cpp
│  ├─ bin/           # 构建产物：Cleaner.exe（静态链接，无运行时依赖）
│  ├─ data/          # dir-map.json（可清理目录映射表）
│  └─ 启动Cleaner.cmd
├─ Clicker/          # 连点器（原生 C++ 版）
│  ├─ src/           # 页面：index.html / styles.css / renderer.js / bridge.js
│  ├─ native/        # 宿主：main.cpp / clicker.cpp / webview_host.*
│  ├─ bin/           # 构建产物：Clicker.exe + WebView2Loader.dll
│  └─ 启动Clicker.cmd
├─ Dedupe/           # 重复检测（原生 C++ 版）
│  ├─ src/           # 页面：index.html / styles.css / app.js / bridge.js
│  ├─ native/        # 宿主：main.cpp / engine.cpp / hash.cpp / config.cpp / webview_host.*
│  ├─ bin/           # 构建产物：Dedupe.exe + WebView2Loader.dll
│  ├─ build-dedupe.cmd  # 一键编译（bat 只做引导，逻辑在 ps1）
│  └─ 启动Dedupe.cmd
├─ MemClean/         # 内存清理（原生 C++ 版）
│  ├─ src/           # 页面：index.html / styles.css / renderer.js / bridge.js
│  ├─ native/        # 宿主：main.cpp / engine.cpp / store.cpp / webview_host.*
│  ├─ bin/           # 构建产物：MemClean.exe + WebView2Loader.dll
│  └─ 启动MemClean.cmd
├─ Optimize/         # 系统优化（原生 C++ 自绘，纯 Win32）
│  ├─ native/        # 源码：main.cpp / engine.cpp
│  ├─ bin/           # 构建产物：Optimize.exe
│  └─ 启动Optimize.cmd
├─ Monitor/          # 监控器（原生 C++ + GDI+）
├─ video/            # 视频下载器（原生 C++ 自绘）
│  ├─ native/        # 源码：main.cpp / backend.cpp（yt-dlp 管道、WinHTTP 下载、Cookie 解密）
│  ├─ tools/         # yt-dlp.exe（单文件，自带解释器）+ ffmpeg（单 exe，ffprobe 已删，代码从不调用）
│  ├─ bin/           # 构建产物：video.exe
│  ├─ playwright_parser.py / playwright_web_scan.py / pw_launch.py  # 仅剩的 Python 解析脚本
│  └─ 启动下载器.bat
├─ runtime/          # 共享 Python 运行时（只给 Playwright 用）
├─ extern/           # 第三方工具（不入库）
├─ tools/            # 构建辅助脚本（图标、同步、收尾）
├─ build/            # 图标等构建资源
├─ assets/           # 应用图标集
├─ CMakeLists.txt    # 可选 CMake 构建
├─ build-launcher.cmd / build-launcher.ps1  # 一键编译启动器
├─ start-qingyan.ps1 # 启动脚本（检测/编译/补 Loader.dll/查 WebView2 运行时）
├─ 启动清砚.cmd      # 双击入口（引导到 start-qingyan.ps1）
└─ commit.cmd        # 一键提交
```

## 环境要求

- Windows 10 / 11 x64，系统自带 **WebView2 运行时**（Win11 默认预装）
- 编译需要 MinGW-w64 工具链（便携版 `C:\tools\w64devkit\w64devkit` 即可）与 WebView2 SDK（`E:\toolchains\webview2`），路径可用 `-MingwPath` / `-WebView2Path` 覆盖
- 启动器与全部内置工具都已是原生 C++，不需要 Node.js / Electron / 预装 Python。项目里唯一保留的 Python 运行时在 `runtime\`，只服务于视频下载器的网页解析（Playwright）

Python 工具**不需要单独安装 Python**：它们共用 `runtime/python` 下独立的 CPython 3.11.8 与共享 site-packages，首次运行时由 `runtime/init-runtime.ps1` 自动下载安装，避免污染全局环境。

## 快速开始

```bat
启动清砚.cmd
```

直接拉起 `bin\QingYan.exe`；若尚未构建，先执行 `build-launcher.cmd`。`启动清砚.cmd --dry-run` 只打印解析出的路径，不启动。

## 构建

```bat
build-launcher.cmd
```

脚本（`build-launcher.ps1`）依次：编译 `src/app.rc`（图标 + DPI 清单）→ 编译并链接 `QingYan.exe` → 复制 `WebView2Loader.dll` 到 `bin\`。产物为 `bin\QingYan.exe` + `bin\WebView2Loader.dll`，两者必须同目录。

需要改路径时（例如换工具链）：

```powershell
.\build-launcher.ps1 -MingwPath D:\toolchains\mingw64 -WebView2Path D:\sdk\webview2
```

也可用 CMake：`cmake -B build-cmake -DWEBVIEW2_SDK=<SDK目录>` 后 `cmake --build build-cmake`。

## 技术要点

- **无边框窗口**：`WS_POPUP | WS_THICKFRAME` + `WM_NCCALCSIZE` 返回 0；命中测试挂在 WebView2 所有子窗口上，四边可拖动缩放；标题栏拖动由前端 `beginWindowDrag` 触发系统拖动。
- **毛玻璃**：优先 `DwmSetWindowAttribute(DWMWA_SYSTEMBACKDROP_TYPE = TRANSIENT)` + 圆角，Win10 回退到未公开的 `SetWindowCompositionAttribute(ACCENT_ENABLE_ACRYLICBLURBEHIND)`。
- **WebView2 加载本地页面**：`SetVirtualHostNameToFolderMapping` 把 `src/renderer` 映射为 `https://app.qingyan.local`，避免 `file://` 限制。
- **通信**：`bridge.js` 注入并暴露 `window.qingyan`，调用走 `chrome.webview.postMessage`；C++ 侧在工作线程分发 24 个方法，结果回投到 UI 线程。
- **数据兼容**：沿用原来的 `%APPDATA%\清砚`（`apps/<id>/meta.json` + `icon.png`、`settings.json`），WebView2 缓存另存于 `%APPDATA%\清砚\WebView2`。
- **文件拖放**：WebView2 关闭外部拖放（`AllowExternalDrop(FALSE)`），改由宿主 `IDropTarget` 取 `CF_HDROP`，因此目录与文件都能拿到真实路径。

## 关于 Electron（已彻底移除）

启动器与所有子工具的 Electron 依赖已全部删除：`node_modules/`、`.electron-cache/`、`.node/`、`dist/`、各工具的 `package.json` / `main.js` / `preload.js`、以及子工具用的 `tools\electron\`（268 MB）均已从工作区移除。清匣、视频下载器已改为原生 C++，不再有 Electron 回退分支。

需要恢复旧实现时从 git 取回即可（如 `git checkout 6f65438 -- Cleaner/main.js Cleaner/package.json`），但 `node_modules` 需要重新 `npm install`。

## 星页原生版（C++）

星页原来是 Electron 应用，`node_modules` 就有 546 MB。主进程换成 C++ 后，旧的 `node_modules`、`main.js`、`preload.js`、`package.json`、`package-lock.json` **已全部删除**，整个 `StarPage` 目录从 550 MB 降到约 3.4 MB。页面仍是原来那套 HTML/CSS/JS，只把 `preload.js` 换成 `src/bridge.js`（WebView2 注入，暴露同一套 `window.api`）。

```bat
cd StarPage
build-starpage.cmd
```

产物 `StarPage\bin\StarPage.exe`（约 1.5 MB）+ `WebView2Loader.dll`，页面从 `StarPage\src` 直接读取，无需打包。`启动.bat` 只启动原生 exe，若 `bin\StarPage.exe` 不存在则提示先编译；不再有 Electron 回退分支。

- **数据不变**：仍读写 `%APPDATA%\StarPage\data\<账号>.json`、`config.json`、`attachments\<账号>\`，store 规范化逻辑（笔记、标签、设置、视图、主题底色）与 Electron 版一致，两个版本可以互相打开同一份数据。
- **附件预览**：页面跑在 `https://app.starpage.local`（`SetVirtualHostNameToFolderMapping` 映射 `src`）。Chromium 不允许 https 页面加载 `file://` 图片，所以附件走自定义主机 `https://attach.starpage.local`，由宿主 `WebResourceRequested` 直接流式回传磁盘文件。
- **云端同步**：`cloud.cpp` 用 WinHTTP 实现 `/api/login`、`/api/store`（含 `baseRevision` 冲突处理）、`/api/health`、`/api/attachment(s)`，没有第三方 HTTP 依赖；后台线程按 900 ms 去抖推送，网络恢复后自动补传。
- **窗口**：无边框 + `DWMWA_SYSTEMBACKDROP_TYPE`（云母，Win10 回退亚克力），四边手动缩放命中测试，标题栏拖动由 `bridge.js` 监测 `-webkit-app-region: drag` 后走 `WM_NCLBUTTONDOWN`。
- **托盘 / 快捷键**：`Control+Alt+N` 全局快速记一笔，托盘菜单可显示窗口、快速记一笔、切换关闭到托盘、退出；关闭行为以页面设置为准（`closeToTray`）。
- **启动器集成**：`launchFromSource` 会先看 `bin\<目录同名>.exe`，命中就直接拉起原生程序，不再要求 `package.json`，所以启动器里「星页」条目无需改动。

## 监控器原生版（C++）

监控器原来是 `Monitor.ps1`（WinForms + WMI）。磁盘与 GPU 每 5 秒要查一次 CIM，单次约 300ms 且全部压在 UI 线程上，拖动窗口时只能靠暂停采集换流畅。现在主体换成原生 C++：无 PowerShell、无 .NET、无 WebView2。

```bat
cd Monitor
build-monitor.cmd
```

产物 `Monitor\bin\Monitor.exe`（约 280 KB），日志仍写在 `Monitor\logs\`。工具链与启动器相同（默认 `C:\tools\w64devkit\w64devkit`，可用环境变量 `MON_MINGW` 覆盖）。

- **界面不变**：296×216 展开 / 296×62 紧凑，圆角 10、右上角置顶；CPU / 内存 / 磁盘 / 网络 / GPU 五行加进度条，底部是日志写入状态，配色与字号沿用旧版，绘制改由 GDI+ 完成（双缓冲，无闪烁）。
- **采集改本地 API**：CPU `GetSystemTimes` 差值、内存 `GlobalMemoryStatusEx`、磁盘与 GPU 走 PDH 性能计数器（`\PhysicalDisk(_Total)`、`\GPU Engine(*)\Utilization Percentage`、`\GPU Adapter Memory(*)\Dedicated Usage`，按 `luid/eng` 归组后取最大值）、网络 `GetIfTable2` 差分。单次采样从数百毫秒降到个位数毫秒，界面重绘不会再被采集拖住（拖动期间仍按旧版习惯暂停采集，松手 300ms 后恢复）。
- **GPU 三态判定保留**：显存总量读注册表 `HardwareInformation.qwMemorySize`（避开 `AdapterRAM` 4GB 截断），排除 Microsoft Basic / ToDesk / 虚拟 / 远程显示适配器；`ok`、`nodriver`、`readfail` 三种状态与旧版一一对应，"驱动已装但读不到计数器"仍单独显示。判定失败后每 5 秒复查一次，GPU 被唤醒或驱动重启后会自动恢复成 `ok`。
- **日志格式不变**：`perf_yyyy-MM-dd.txt` 依旧是 UTF-8 BOM + 表头，每 10 秒追加一行，字段名与顺序、数值精度都和旧版相同，旧的分析脚本可以直接接着用；异常仍按来源 5 分钟限频写 `error.log`。
- **启动与集成**：`启动Monitor.cmd` 直接拉起 `bin\Monitor.exe`；启动器里的「监控器」条目从 `powershell` 改为 `source`（走 `bin\<同名>.exe`），老条目在下次启动启动器时自动迁移。单实例仍用 `Local\QingYan.Monitor.Overlay` 互斥量。
- **旧脚本**：`Monitor.ps1` 与 `启动Monitor.vbs` 已删除，`启动Monitor.cmd` 只拉起原生 exe。

## 内存清理原生版（C++）

内存清理原来是 Python + PyQt5（`main.py` / `memory_cleaner.py` / `store.py` / `gui.py`），界面靠 Qt 玻璃窗与托盘。现在主体换成原生 C++ + WebView2，界面仍是原来的那套页面，不再需要 PyQt5 与共享 Python 运行时。

```bat
cd MemClean
build-memclean.cmd
```

产物 `MemClean\bin\MemClean.exe`（约 1.5 MB）+ `WebView2Loader.dll`，页面从 `MemClean\src` 直接读取。工具链与启动器相同（默认 `C:\tools\w64devkit\w64devkit`，环境变量 `MC_MINGW` / `MC_WEBVIEW2` 可覆盖 SDK 路径）。

- **清理引擎等价**：仍是五步 —— 修剪进程工作集、清空系统工作集、清空系统文件缓存、刷新已修改页面、释放待机列表；状态词 `done / partial / excluded / skipped / failed` 与每步提示文案逐字沿用。Win32 调用改为运行时解析（`psapi.dll` 的 `EmptyWorkingSet`、`ntdll.dll` 的 `NtSetSystemInformation`、`kernel32.dll` 的 `SetSystemFileCacheSize`），缺权限时按旧逻辑降级而不是崩。
- **数据不变**：`MemClean\config.json`（`enabled` / `intervalMinutes` / `paused` / `depth`）与 `MemClean\data\last-result.json` 的字段和顺序完全一致，`saveResult` 仍追加 `at` 与 `mode`，旧数据可直接沿用，两个版本互不冲突。
- **静默契约不变**：`MemClean.exe --clean --report <文件>` 写 `{"ok":true,"result":{...}}` 并退出 0，`--depth light|deep` 可选（缺省跟随 `config.json`）。启动器「内存清理」的定时清理与托盘清理仍走这条命令。
- **窗口 / 托盘**：无边框 580×812（最小 540×750），云母材质（Win10 回退亚克力），四边手动缩放；托盘菜单保留显示窗口、立即清理、深度清理模式、暂停/继续定时清理、退出，关闭按钮仍收进托盘。单实例优先用 `Global\MemClean.Native.Mutex`，普通用户无 `SeCreateGlobalPrivilege` 时自动退回 `Local\MemClean.Native.Mutex`。
- **启动与集成**：`启动MemClean.cmd` 直接拉起 `bin\MemClean.exe`（`--dry-run` 只打印解析后的路径）；启动器里的「内存清理」条目从 `python`（`main.py`）改为 `source`，老条目在下次启动启动器时自动迁移，`launchFromPython` 也会优先尝试 `bin\<目录同名>.exe` 兜底。
- **旧 Python 文件**：`main.py`、`memory_cleaner.py`、`store.py`、`gui.py`、`launch.ps1` 已删除，依赖清单里也去掉了 PyQt5。

## 清匣原生版（C++）

清匣原来是 Electron 应用（`main.js` + `preload.js` + `src\renderer`）。现在整套界面换成纯 Win32 自绘（`native\main.cpp` / `pages.cpp` / `controls.cpp` / `raster.cpp` / `shell.cpp` / `theme.cpp`），静态链接、无运行时依赖，也不需要 `tools\electron`。

```bat
cd Cleaner\native
build.bat
```

产物 `Cleaner\native\Cleaner.exe`，复制到 `Cleaner\bin\Cleaner.exe` 后由 `启动Cleaner.cmd` 与启动器（`source` 条目）直接拉起。

- **清理逻辑不变**：`backend.cpp` 仍按 `data\dir-map.json`（约 136 KB 的目录映射表）扫描候选目录，分类展示体积并可逐项清理；设置存 `%LOCALAPPDATA%\CleanerNative\settings.ini`。
  - 注意 `DirMapPath()` 的查找顺序是 `data\dir-map.json`、`..\data\dir-map.json`，exe 放在 `bin\` 时命中的是 `Cleaner\data\dir-map.json`，不必再传路径。
- **启动与集成**：`启动Cleaner.cmd` 只做引导（纯 ASCII + CRLF，`--dry-run` 打印解析路径）；启动器里「清匣」条目已从 Electron 迁移为 `source`。

## 系统优化原生版（C++）

系统优化原来是 Python + customtkinter（`main.py` / `optimizer.py` / `gui.py`），靠重装脚本合集按模块 id 静默执行。现在换成纯 Win32 自绘（`native\main.cpp` + `engine.cpp`），不再需要 Python 运行时。

```bat
cd Optimize
build-optimize.cmd
```

产物 `Optimize\bin\Optimize.exe`，`启动Optimize.cmd` 与启动器（`source` 条目）直接拉起。

- **引擎等价**：`engine.cpp` 保留原来的模块表与命令行契约，按模块 id 依次执行、回报状态与日志，不弹控制台窗口。
- **旧 Python 文件**：`main.py`、`optimizer.py`、`gui.py`、`requirements.txt`、`launch.ps1` 已删除。

## 连点器原生版（C++）

连点器原来是 Python + PyQt5（`main.py` / `gui.py` / `mouse_clicker.py` / `keyboard_player.py` / `config.py`），界面是一套 480×660 的深色「夜幕」窗口，点击与按键都靠 `pynput`。现在主体换成原生 C++ + WebView2，旧的 Python 文件已全部删除，页面沿用原来的 HTML/CSS/JS。

```bat
cd Clicker
build-clicker.cmd
```

产物 `Clicker\bin\Clicker.exe`（约 1.4 MB）+ `WebView2Loader.dll`，页面从 `Clicker\src` 直接读取。工具链与启动器相同（默认 `C:\tools\w64devkit\w64devkit`，环境变量 `CLICKER_MINGW` / `CLICKER_WEBVIEW2` 可覆盖）。

- **连点等价**：仍用 `SendInput` 发鼠标按下/抬起，间隔 10–10000 ms、按钮左/中/右、最大次数 0 表示无限；运行中每 100 ms 回报一次计数，状态 `running / stopped / completed` 与旧版一一对应。
- **键盘映射等价**：序列支持 `["a","b",["ctrl","c"]]` 与 `"a, b, ctrl+c, enter"` 两种写法（含全角逗号/加号归一化），组合键按顺序按下、逆序抬起；每条映射可设间隔、循环次数（0 无限）与启用开关。
- **全局热键**：`WH_KEYBOARD_LL` 低级钩子，F8 切换连点、F9 紧急停止连点与按键执行；钩子**主动忽略 `LLKHF_INJECTED`**，避免自己 `SendInput` 打出的按键反过来触发映射形成死循环。钩子安装失败时回退 `RegisterHotKey` 只注册 F8/F9。
- **数据与迁移**：配置改存 `%APPDATA%\Clicker\config.json`（含窗口位置/大小、`key_mappings`），首次运行会把旧的 `Clicker\config.json` 迁移过来；旧版 `key_mappings` 是 dict 形式，读取时自动转成数组。日志写 `%APPDATA%\Clicker\logs\app.log`。
- **窗口 / 托盘**：无边框 480×660（最小 440×580），云母材质（Win10 回退亚克力），四边手动缩放；托盘菜单「显示窗口 / 退出连点器」；关闭时若连点或按键执行中会先弹确认框。单实例用 `Global\QingYan.Clicker.Mutex`。
- **启动与集成**：`启动Clicker.cmd` 直接拉起 `bin\Clicker.exe`（`--dry-run` 只打印解析后的路径）；启动器里的「连点器」条目从 `python`（`main.py`）改为 `source`，老条目在启动器下次启动时由 `ensureNativeApp()` 就地迁移，`launchFromPython` 也会优先尝试 `bin\<目录同名>.exe` 兜底；Python 依赖表里已移除 `PyQt5`、`pynput`。

## 视频下载器原生版（C++）

视频下载器原来是 Electron（`main.js` + `src/renderer`），现在界面换成原生 C++ 自绘（框架取自 `E:\C++` 的玻璃拟态预置界面，配色沿用原版「夜幕」主题）。后端也已去掉 Python 主导的部分：yt-dlp 改用官方单文件 `video\tools\yt-dlp.exe`（自带解释器，不再需要 `runtime\python -m yt_dlp`），Cookie 扫描改为 C++ 本地实现，只有网页/平台直链解析仍交给 Playwright 脚本。

```bat
cd video\native
build.bat
```

产物 `video\bin\video.exe`（约 3.2 MB，静态链接、无 DLL 依赖），启动器与 `启动下载器.bat` 都会直接拉起它。

> `video\tools\` 里的 yt-dlp.exe 与 ffmpeg 体积大、不入库（由 `video\.gitignore` 排除），clone 后需自行补齐：yt-dlp 从 `https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp.exe` 下载放到 `video\tools\yt-dlp.exe`；ffmpeg 放到 `video\tools\ffmpeg-*\bin\ffmpeg.exe`（`ffmpegExe()` 会递归查找）。

- **界面等价**：五段平台切换（B站 / 抖音 / 快手 / 小红书 / 网页抓取）、批量链接输入、画质与线程下拉、保存目录与浏览、字幕/图片开关与图片尺寸阈值、Cookie 导入与状态、进度条与状态文本、打开目录/停止/开始、运行日志、Cookie 报告与大会员提示弹窗，位置与语义与原版一致。
- **yt-dlp 走单文件**：`ytdlpExe()` 依次查找 `tools\yt-dlp.exe`、`tools\yt-dlp\yt-dlp.exe`、`yt-dlp.exe`，命中即用；版本探测直接 `yt-dlp.exe --version`（当前 2026.11.23）。B站仍走 yt-dlp（1080p60→360p 自动降级、`--concurrent-fragments`、字幕 `zh-CN,zh-Hans,en`）。
- **Cookie 扫描改 C++**：不再调用 `scan_cookies.py`。`backend.cpp` 内直接读 Chrome/Chromium 的 `Cookies` 库（动态加载 `winsqlite3.dll`），`v10/v11` 走 DPAPI（`CryptUnprotectData`），`v20/v21` 走 BCrypt AES-GCM（nonce 12 / tag 16）；结果导出的字段与旧脚本 JSON 契约一致，并照旧写出 `video\cookies_export.txt`。
  - 已知限制：Chrome 的 v20 App-Bound 加密需要 IElevator 高权限，本地无法解开（Python 版同样解不开）。遇到全是 v20 时程序会提示改用浏览器插件导出 `cookies.txt`。
- **ffmpeg 只留一个**：`ffprobe.exe`（141 MB）已删除——C++ 代码从不调用它，yt-dlp 合并音视频只走 ffmpeg；实测删后下载 B 站双流仍能正常合成并解码完整。
- **原生下载器**：Range 探测后 ≥2 MB 且支持 206 才开多线程（8/16 线程、part 文件续传、失败退避），否则单线程回退；进度 0–99%，合并后置 100%，与 Node 版 `downloadHttp` 行为对齐。
- **设置沿用**：`%LOCALAPPDATA%\LightningDownload\settings.json` 保存平台/画质/线程/字幕/图片/目录/尺寸。
- **仅存的 Python**：`playwright_parser.py`（抖音/快手/小红书直链）、`playwright_web_scan.py`（网页抓取 m3u8，交给 ffmpeg）、`pw_launch.py`（定位 `runtime\ms-playwright`）。旧的 `main.js`、`preload.js`、`package.json`、`launch.ps1`、`src\`（除 `src\renderer\assets\icon.ico` 仍被窗口图标引用）、`scan_cookies.py`、`bili_downloader.py` 均已删除。

## 提交代码

```bat
commit.cmd
```

`git add -A` → 输入提交说明（直接回车用时间戳兜底）→ commit → 若已配置远程则询问是否 push。

## 不入库的内容

以下内容已在 `.gitignore` 中排除，克隆后按需自行生成：

- `dist/`、`node_modules/`、`.node/`、`.electron-cache/` —— 构建产物与依赖
- `extern/` —— 体积大的第三方二进制（最大单文件超过 200 MB）
- `runtime/python/`、`runtime/ms-playwright/` —— 运行时
- 日志、崩溃记录、Cookie 缓存、本地配置与各工具的运行数据

## 脚本编码规范

Windows 脚本的编码与换行有硬性要求，详见 [AGENTS.md](AGENTS.md)：`.bat/.cmd` 必须纯 ASCII + CRLF，`.ps1` 必须 UTF-8 with BOM + CRLF，bat 只做引导、逻辑放 ps1。

## 许可

MIT
