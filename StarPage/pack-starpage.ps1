# 发布打包：单文件 exe（页面与 WebView2Loader.dll 已内嵌），产物在 dist\
#   dist\StarPage.exe         ← 直接发这个，别人双击就能用，不需要 src / dll
#   dist\StarPage-单文件.zip   ← 需要走聊天工具传输时用这个（内含 exe + 使用说明）
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$exe = Join-Path $root 'bin\StarPage.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "缺少 $exe（先跑 build-starpage.cmd）" }

$distDir = Join-Path $root 'dist'
New-Item -ItemType Directory -Force -Path $distDir | Out-Null
$target = Join-Path $distDir 'StarPage.exe'
Copy-Item -LiteralPath $exe -Destination $target -Force

$readme = @'
星页（StarPage）单文件版
========================

就一个 StarPage.exe，页面和 WebView2Loader.dll 已经内嵌在程序里，
直接双击运行即可，不用再拷任何 src 目录或 dll。

第一次运行
----------
· 需要系统里有 WebView2 运行时（Win10/11 一般自带；精简版系统可能没有）。
  没有的话下载安装一次：https://developer.microsoft.com/microsoft-edge/webview2/
· 首次打开会要求登录服务器：地址填你的服务端（例：103.229.125.32:8787）、账号密码。
  登录后笔记会从云端整库拉下来。
· 可以放在任意目录（桌面、U 盘都行），不写注册表、不留安装残留，删掉 exe 就干净了。

数据在哪
--------
笔记、设置、附件、同步状态都在 %APPDATA%\StarPage\（漫游目录，不在 exe 旁边）。
想换电脑带数据：把 %APPDATA%\StarPage 整个拷过去。
程序第一次启动会把内嵌页面解压到 %APPDATA%\StarPage\runtime\<版本>\，可随时删除，自动重建。

白屏排查
--------
· 先看 %APPDATA%\StarPage\logs\app.log 里 pageDir= 那一行：
  指向 ...\runtime\...\page 说明页面正常；带「index.html 缺失」则是解压失败（多为被杀软拦截）。
· 再看 exe 同目录的 webview2.log，出现 Failed to create WebView2 environment 就是缺运行时。
'@
$readmePath = Join-Path $distDir '使用说明.txt'
Set-Content -LiteralPath $readmePath -Value $readme -Encoding UTF8

$stageDir = Join-Path $distDir '_stage'
if (Test-Path -LiteralPath $stageDir) { Remove-Item -LiteralPath $stageDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null
Copy-Item -LiteralPath $target -Destination (Join-Path $stageDir 'StarPage.exe') -Force
Copy-Item -LiteralPath $readmePath -Destination (Join-Path $stageDir '使用说明.txt') -Force

$zipPath = Join-Path $distDir 'StarPage-单文件.zip'
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -Path (Join-Path $stageDir '*') -DestinationPath $zipPath -CompressionLevel Optimal
Remove-Item -LiteralPath $stageDir -Recurse -Force

$exeSize = [math]::Round((Get-Item -LiteralPath $target).Length / 1MB, 2)
$zipSize = [math]::Round((Get-Item -LiteralPath $zipPath).Length / 1MB, 2)
Write-Host ("单文件 exe：" + $target + "（" + $exeSize + " MB）")
Write-Host ("压缩包：" + $zipPath + "（" + $zipSize + " MB）")
