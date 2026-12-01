# 清匣 Cleaner · C++ 原生版

把原来的 Electron 版「清匣 Cleaner」用纯 C++ / Win32 重写，界面沿用 `E:\C++` 项目的玻璃拟态框架（自写软件光栅器 + SDF 圆角 + 玻璃面板 + 矢量图标 + 主题过渡），功能与按钮位置保持原样。

## 运行

直接双击 `native\Cleaner.exe`（单文件，无需解包、无需运行时）。

- 以管理员身份运行时才能清理「Windows 临时目录 / 系统缓存」；普通权限下会降级为只处理当前用户目录，侧栏「管理员身份」卡片会提示状态。
- 首次启动会自动扫描一次，结果约 5–10 秒；指定清除页默认停在「主目录」。
- 单实例运行：已经在跑时再启动，新的进程会直接把原窗口提到前台（最小化状态会还原）后退出，不会出现两个实例同时扫描。

## 构建

```
cd native
build.bat
```

`build.bat` 调用 `C:\tools\w64devkit\w64devkit\bin\g++.exe` 与 `windres`，参数为
`-municode -mwindows -std=c++17 -finput-charset=UTF-8 -fexec-charset=UTF-8`，
链接 `gdi32 user32 shell32 ole32 oleaut32 uuid dwmapi shlwapi comctl32`，输出 `Cleaner.exe`。

## 三个模式

| 模式 | 行为 |
| --- | --- |
| 简单模式 | 自动扫描，汇总「可安全清理」总量，一键清理推荐项（清理前弹确认框，逐项列出与合计大小） |
| 高级模式 | 5 张分类卡（Windows 临时目录 / 当前用户临时目录 / 回收站 / 系统缓存 / 浏览器缓存），逐项勾选、标注风险与「需管理员」，确认后清理 |
| 指定清除 | 4 个根（主目录、AppData\Local、LocalLow、Roaming），列出全部直接子目录，按 `dir-map.json` 标注类型、说明、风险与建议，勾选后移入回收站（可还原） |

分类卡里的「回收站」是清空（不可恢复），因此在高级模式里默认不勾选；指定清除的移入回收站走 `SHFileOperationW` + `FOF_ALLOWUNDO`。回收站的大小统计与清空直接用 shell32 的 `SHQueryRecycleBin` / `SHEmptyRecycleBin`，不启动 PowerShell，秒级返回。

## 性能

- 指定清除的目录大小统计按目录并行（最多 4 路，`_beginthreadex`），四个根全部统计完约 20 秒；进度按条回传，不会卡界面。
- 背景、面板、图标全部走自写软件光栅器，除此之外只用系统 GDI 画字，无第三方库。

## 目录结构

```
native/
├─ app.h          共用声明、全局状态、控件 ID、后端接口、资源结构
├─ raster.cpp     帧缓冲、SDF 圆角/圆环/发光、背景合成、字体度量
├─ theme.cpp      8 套调色板、主题插值过渡、GlassPanel
├─ controls.cpp   命中区、按钮（6 种风格）、复选、胶囊标签、进度条、滚动条、矢量图标
├─ pages.cpp      三个页面的布局与绘制（指定清除页为固定头部 + 列表内部滚动）
├─ shell.cpp      标题栏 / 侧边栏 / 状态栏 / 内容区 / 确认弹窗 / 总装绘制
├─ backend.cpp    扫描、清理、回收站统计与清空、目录树删除、dir-map JSON 解析、工作线程
├─ main.cpp       全局状态实现、WndProc、点击语义、输入与滚动、DPI、设置持久化、WinMain
├─ app.rc/app.ico 资源与图标
├─ data/          运行时读取的 dir-map.json（默认从 ..\data 复制）
└─ tools/shot.ps1 截图/点击脚本（开发期用于回归比对，可删）
```

## 数据与设置

- `data\dir-map.json`：顶层 `version` + `entries`（home / appdata-local / appdata-locallow / appdata-roaming）+ `protected`；每条含 `name / category / type / advice(safe|caution|avoid) / reason / description / risk`。缺失时不会崩，只显示「未收录」。
- 设置：`%LOCALAPPDATA%\CleanerNative\settings.ini`，记录 `theme / mode / sort`。

## 安全约定

- 个人文件夹（下载 / 文档 / 桌面 / 图片 / 视频 / 音乐 / 收藏夹）、OneDrive、映射表中 `advice=avoid` 或 `risk=protected` 的目录一律不可勾选；映射表读不到时还有一份写死的兜底名单，避免误删。
- 简单模式只处理可再生的临时文件与缓存；回收站与系统级目录必须到高级模式逐项确认。
- 删除目录树时跳过符号链接/联接点，只删目标目录内部内容。
- 正在被占用的文件会被跳过并在结果里列出，不会卡住整轮清理。

## 已知限制

- 扫描/清理期间关闭窗口会直接结束进程，未完成的操作随之中断（没有「取消」按钮）。
- 搜索框支持直接键入，中文需要输入法上屏后逐字送入（未做完整 IME 组字框，候选窗由系统输入法自己显示）。
- 目录大小统计是遍历式的，超过 20 万个子项会截断并标注。

