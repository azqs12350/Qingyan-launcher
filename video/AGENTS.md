# AGENTS.md

## Windows 脚本编码规范（强制）

本目录及其子目录内新建或修改的 Windows 脚本必须遵守以下规则，并在交付前自检、修复。

### 1. .bat / .cmd：纯 ASCII + CRLF

- 文件内容（含注释、`echo`、变量值）必须是纯 ASCII（0x00–0x7F），不得出现中文或其他非 ASCII 字符。cmd.exe 按系统 ANSI 代码页（中文环境为 GBK）解析批处理文件，非 ASCII 字节会被拆成碎片命令，导致“不是内部或外部命令”等随机错误。
- 换行必须是 CRLF（`\r\n`），不得使用 LF。
- 中文提示、日志与错误信息一律不写进 bat，放到 ps1 里输出。

### 2. .ps1：UTF-8 with BOM + CRLF

- 文件必须以 UTF-8 BOM（字节 `EF BB BF`）开头，换行 CRLF。
- Windows PowerShell 5.1 在无 BOM 时按 ANSI/GBK 读取脚本，中文会乱码甚至语法报错，因此 BOM 是硬性要求。

### 3. bat 只做引导，逻辑放 ps1

- bat 只负责定位自身目录并调用同目录 ps1：

```bat
@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0xxx.ps1"
```

- `%~dp0` 自带结尾反斜杠，拼接写成 `"%~dp0name.ps1"`，路径必须加双引号。
- 不要用 `chcp 65001` 硬扛编码，也不要在 bat 里内联带中文的 `powershell -Command "..."`。

### 4. 路径处理

- 含空格或中文的路径一律加双引号。
- ps1 中处理文件路径使用 `-LiteralPath`（含 `Test-Path -LiteralPath`），避免 `[`、`]`、`*`、`?` 被当作通配符。

### 5. 交付前自检（必须执行并修复后再交付）

- bat 无非 ASCII 字符：

```powershell
Select-String -Path .\xxx.bat -Pattern '[^\x00-\x7F]'   # 必须无输出
```

- bat 换行为 CRLF：读原始字节确认只有 `0D 0A`，不存在孤立 `0A`。
- ps1 前三字节应为 `239 187 191`：

```powershell
[System.IO.File]::ReadAllBytes('.\xxx.ps1')[0..2] -join ','   # 应为 239,187,191
```

- 通过实际入口（bat）运行一次，确认没有“不是内部或外部命令”“系统找不到指定的路径”。
- 破坏性脚本（清理/删除数据）只做上述静态检查，不实际运行。
- 修改既有脚本时不得改变文件名、目录结构与功能，只修编码、换行及由此产生的错误。
