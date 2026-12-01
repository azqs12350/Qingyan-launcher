# 重复检测（Dedupe）· C++ 原生版

图片 / 视频 / 重复文件 / 空文件夹四类扫描，界面走 Win32 无边框窗口 + WebView2，扫描、哈希、删除全部在 C++ 里完成，不依赖 Python 运行时、OpenCV、ffmpeg。

界面配色与控件风格取自 `E:\C++` 的设置界面原型（玻璃拟态）：背景竖渐变 + 四角彩色光斑、半透明玻璃面板 + 顶部高光描边、强调色 `#3B82F6`、圆角 16px、Microsoft YaHei UI。

## 启动

```bat
启动Dedupe.cmd
```

`启动Dedupe.cmd` 只做引导（纯 ASCII + CRLF），直接拉起 `bin\Dedupe.exe`；`--dry-run` 只打印解析后的路径，不启动。启动器里的「重复检测」条目同样是 `source` 直跑原生 exe。

## 编译

```bat
build-dedupe.cmd
```

`build-dedupe.cmd` → `build-dedupe.ps1`：

1. 用 `build\icon.png` 生成 256×256 的 PNG-in-ICO 到 `native\dedupe.ico`；
2. `windres --codepage=65001` 编译 `native\app.rc`（图标 + PerMonitorV2 清单）；
3. g++ 编译 `native\*.cpp`，链接 `ole32 oleaut32 uuid user32 gdi32 shell32 shlwapi comctl32 dwmapi windowscodecs mfplat mfreadwrite mfuuid propsys advapi32`，输出 `bin\Dedupe.exe`；
4. 从 WebView2 SDK 复制 `WebView2Loader.dll` 到 `bin\`。

工具链路径可用环境变量覆盖：`DD_MINGW`（默认 `C:\tools\w64devkit\w64devkit`）、`DD_WEBVIEW2`（默认 `E:\toolchains\webview2`）。

## 扫描算法

| 模式 | 判重方式 |
| --- | --- |
| 重复图片 | WIC 解码 → 32×32 缩放 → 灰度 → 左上 8×8 DCT-II → 中位数取 64 位 pHash，汉明距离 ≤ 阈值（0~10）即同组 |
| 重复视频 | Media Foundation `IMFSourceReader` 按时间比例取 5 帧，逐帧 pHash 后取平均最小距离，相似度 = 1 − 距离/64，门槛 `0.5 + 阈值/10 × 0.4` |
| 重复文件 | 先按文件大小预筛，再算 MD5（自写实现），排除图片/视频扩展名 |
| 空文件夹 | `std::filesystem` 递归收集后自底向上判定：无文件且子目录都算空，父目录才算空（`A\B\C` 里 `C` 为空时 `B`、`A` 一并列出），删除按深度倒序执行 |

并查集聚组，代表文件取创建时间最早的那份（相同则按路径序），其余为副本；界面扫描结束后自动勾选副本，删除后若代表文件被删则把第一个剩余副本提升为代表。图片/视频模式先按「哈希完全相同」直接聚组，再只对不同哈希做两两比较，避免 N 张相同图跑 N²/2 次汉明距离。删除用 `DeleteFileW` / `RemoveDirectoryW`（永久删除，不走回收站，与旧版一致），遇到只读文件会先清只读属性再试一次。日志写本地时间，超过 2 MB 自动只保留尾部 512 KB。

## 目录

```
Dedupe/
├─ src/                # 页面：index.html / styles.css / app.js / bridge.js
├─ native/             # 宿主：main.cpp / engine.cpp / hash.cpp / config.cpp / webview_host.*
│  ├─ scan_test.cpp    # 离屏自测入口（不参与发布构建）
│  ├─ app.rc / app.manifest / dedupe.ico
├─ build/              # 构建期资源：icon.png + 界面预览.png + ui_test.ps1（CDP 端到端测试）
├─ bin/                # 产物：Dedupe.exe + WebView2Loader.dll
├─ config.json         # 配置：last_directory / similarity_threshold / recursive / display_batch_size / file_types ...
├─ analysis_log.txt    # 扫描与删除日志
├─ build-dedupe.cmd / build-dedupe.ps1
└─ 启动Dedupe.cmd
```

配置与日志都落在 `Dedupe\` 根目录：程序启动时取 exe 所在目录，若目录名是 `bin` 则上溯一级。

## 调试

- 设 `DEDUPE_DEVTOOLS_PORT=9337` 后再启动，会给 WebView2 加 `--remote-debugging-port`，可用 `build\ui_test.ps1` 通过 CDP 驱动界面做端到端测试（扫描 → 删除 → 统计 → 日志 → 截图）。不设这个变量时不会开启任何调试端口。
- 扫描逻辑可离屏验证：把 `native\scan_test.cpp` 编译成 exe，用法 `scan_test.exe <dir> <image|video|file|empty_folder> <workdir> [threshold]`，输出 JSON。

## 旧版说明

重构前的 Python + customtkinter 版本（`legacy\` 及 `launch.ps1`）已删除，需要时从 git 历史取回（`git checkout 6f65438 -- Dedupe/legacy`）。
