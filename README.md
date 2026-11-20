# 清砚 · 桌面工具箱

清砚是一个基于 Electron 的**毛玻璃风格桌面启动器**，把常用的系统清理、维护、下载、记录类小工具聚合到一个窗口里统一管理、统一启动，并附带托盘常驻、图标自定义、多套主题和全局搜索。

## 内置工具

| 工具 | 目录 | 说明 | 技术栈 |
| --- | --- | --- | --- |
| 星页 | `apps/starpage` | 毛玻璃风格 Markdown 记事本，支持 KaTeX 公式、代码高亮、模糊搜索 | Electron |
| 清匣 | `Cleaner` | 空间清理 | Electron |
| 连点器 | `Clicker` | 鼠标自动点击 | Python |
| 重复检测 | `Dedupe` | 图片 / 视频去重 | Python |
| 内存清理 | `MemClean` | 一键释放运行内存 | Python |
| 系统优化 | `Optimize` | 重装脚本合集，支持按模块 id 静默执行 | Python |
| 监控器 | `Monitor` | 系统状态监控 | PowerShell |
| 视频下载器 | `video` | 视频下载（含 Cookie 导入） | Electron + Python |

## 外接工具（`extern/`，不入库）

Motrix 下载器、GeZi 下载器、CPU-Z、Optimizer Duck、QuickMemoryTestOK、ClearTools、疏窗文件管理器。启动器会自动扫描 `extern/` 并按文件名登记为「外部」条目，打包时通过 `extraResources` 一并带入。

## 目录结构

```
综合软件/
├─ src/              # 启动器主进程 / 渲染进程 / 预加载
├─ apps/starpage/    # 星页记事本
├─ Cleaner/          # 清匣 · 空间清理
├─ Clicker/          # 连点器
├─ Dedupe/           # 重复检测
├─ MemClean/         # 内存清理
├─ Optimize/         # 系统优化
├─ Monitor/          # 监控器
├─ video/            # 视频下载器
├─ runtime/          # 共享 Python 运行时安装脚本
├─ extern/           # 第三方工具（不入库）
├─ tools/            # 构建辅助脚本（图标、同步、收尾）
├─ build/            # 图标等构建资源
├─ assets/           # 应用图标集
├─ build.cmd         # 一键打包
├─ 启动清砚.cmd      # 一键启动（首次自动 npm install）
└─ commit.cmd        # 一键提交
```

## 环境要求

- Windows 10 / 11 x64
- Node.js（可放便携版到 `.node\node-vX-win-x64\node.exe`，`build.cmd` 会自动优先使用它）

Python 工具**不需要单独安装 Python**：它们共用 `runtime/python` 下独立的 CPython 3.11.8 与共享 site-packages，首次运行时由 `runtime/init-runtime.ps1` 自动下载安装，避免污染全局环境。

## 快速开始

```bat
启动清砚.cmd
```

首次运行若 `node_modules` 缺失，脚本会自动执行 `npm install --registry=https://registry.npmmirror.com`，随后启动 `node_modules\electron\dist\electron.exe`。也可以手动执行：

```powershell
npm install
npm start
```

## 构建

```bat
build.cmd
```

产物输出到 `dist\清砚\`。构建流程先复用 `.electron-cache` 里的 Electron 压缩包（没有就用 `node_modules\electron\dist` 现场打包），再由 electron-builder 以 `--win dir` 出目录版，最后 `tools\finalize-output.ps1` 做收尾。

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
