# 通过 WebView2 调试端口驱动 Dedupe 界面做端到端自测（仅测试用，不参与发布）。
param(
  [int]$Port = 9337,
  [string]$Screenshot = 'E:\综合软件C++\Dedupe\build\ui_shot.png',
  [string]$Mode = 'image',
  [switch]$StopAfterScan,
  [switch]$ShotOnly
)

$ErrorActionPreference = 'Stop'

function StartApp {
  Get-Process Dedupe -ErrorAction SilentlyContinue | Stop-Process -Force
  # 残留的 WebView2 浏览器进程会复用旧启动参数，必须按 user-data-dir 精确清理
  Get-CimInstance Win32_Process -Filter "Name='msedgewebview2.exe'" |
    Where-Object { $_.CommandLine -like '*Dedupe*WebView2*' } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
  Start-Sleep -Seconds 2
  $env:DEDUPE_DEVTOOLS_PORT = "$Port"
  Start-Process -FilePath 'E:\综合软件C++\Dedupe\bin\Dedupe.exe' -WorkingDirectory 'E:\综合软件C++\Dedupe' | Out-Null
  Start-Sleep -Seconds 8
}

function GetPageSocket([int]$Port) {
  $list = Invoke-WebRequest -Uri ("http://127.0.0.1:$Port/json/list") -UseBasicParsing -TimeoutSec 6
  $pages = $list.Content | ConvertFrom-Json
  foreach ($page in $pages) {
    if ($page.url -like '*app.dedupe.local*' -and $page.type -eq 'page') { return $page.webSocketDebuggerUrl }
  }
  throw 'Dedupe 页面没有出现在调试端口列表中'
}

$script:socket = $null
$script:counter = 0

function ConnectSocket([string]$url) {
  $ws = New-Object System.Net.WebSockets.ClientWebSocket
  $ct = [System.Threading.CancellationToken]::None
  $ws.ConnectAsync([Uri]$url, $ct).Wait()
  $script:socket = $ws
}

function SendJson([string]$json) {
  $bytes = [System.Text.Encoding]::UTF8.GetBytes($json)
  $segment = New-Object 'System.ArraySegment[byte]' -ArgumentList @(,$bytes)
  $script:socket.SendAsync($segment, [System.Net.WebSockets.WebSocketMessageType]::Text, $true, [System.Threading.CancellationToken]::None).Wait()
}

function ReceiveJson {
  $buffer = New-Object byte[] 65536
  $segment = New-Object 'System.ArraySegment[byte]' -ArgumentList @(,$buffer)
  $builder = New-Object System.Text.StringBuilder
  do {
    $result = $script:socket.ReceiveAsync($segment, [System.Threading.CancellationToken]::None).Result
    [void]$builder.Append([System.Text.Encoding]::UTF8.GetString($buffer, 0, $result.Count))
  } while (-not $result.EndOfMessage)
  return $builder.ToString()
}

function Eval([string]$expression) {
  $script:counter += 1
  $id = $script:counter
  $payload = @{ id = $id; method = 'Runtime.evaluate'; params = @{ expression = $expression; returnByValue = $true; awaitPromise = $true } } | ConvertTo-Json -Depth 6 -Compress
  SendJson $payload
  for ($i = 0; $i -lt 30; $i++) {
    $text = ReceiveJson
    $reply = $text | ConvertFrom-Json
    if ($reply.id -eq $id) {
      if ($reply.result -and $reply.result.result -and $reply.result.result.value -ne $null) {
        return [string]$reply.result.result.value
      }
      return ($text)
    }
  }
  return 'no-reply'
}

StartApp
ConnectSocket (GetPageSocket $Port)

Write-Output ('status-before: ' + (Eval "document.getElementById('status').textContent"))
Write-Output ('dir: ' + (Eval "document.getElementById('dirInput').value"))
Write-Output ('threshold: ' + (Eval "document.getElementById('threshold').value + ' | ' + document.getElementById('thresholdHint').textContent"))
Write-Output ('handler: ' + (Eval "typeof document.querySelector('[data-mode=image]').onclick"))

Eval ("document.querySelector('[data-mode=" + $Mode + "]').click()") | Out-Null
Start-Sleep -Seconds 3
Write-Output ('after-scan: ' + (Eval "JSON.stringify({status:document.getElementById('status').textContent, groups:document.querySelectorAll('.group').length, selected:document.getElementById('selectedInfo').textContent, toast:document.getElementById('toast').textContent})"))

function SaveShot([string]$path) {
  $script:counter += 1
  $shotId = $script:counter
  $shotPayload = @{ id = $shotId; method = 'Page.captureScreenshot'; params = @{ format = 'png' } } | ConvertTo-Json -Depth 5 -Compress
  SendJson $shotPayload
  for ($i = 0; $i -lt 30; $i++) {
    $reply = (ReceiveJson) | ConvertFrom-Json
    if ($reply.id -eq $shotId) {
      [System.IO.File]::WriteAllBytes($path, [Convert]::FromBase64String($reply.result.data))
      Write-Output ('screenshot: ' + $path)
      return
    }
  }
}

if ($ShotOnly -or $StopAfterScan) {
  SaveShot $Screenshot
  SaveShot $Screenshot
  $script:socket.CloseAsync([System.Net.WebSockets.WebSocketCloseStatus]::NormalClosure, 'done', [System.Threading.CancellationToken]::None).Wait()
  return
}

Eval "document.getElementById('deleteSelectedBtn').click()" | Out-Null
Start-Sleep -Milliseconds 600
Write-Output ('modal: ' + (Eval "document.getElementById('modalMask').classList.contains('hidden') ? 'hidden' : document.getElementById('modal').querySelector('.body').textContent"))

Eval "document.querySelector('#modal [data-role=ok]').click()" | Out-Null
Start-Sleep -Seconds 3
Write-Output ('after-delete: ' + (Eval "JSON.stringify({status:document.getElementById('status').textContent, groups:document.querySelectorAll('.group').length, selected:document.getElementById('selectedInfo').textContent, rows:document.querySelectorAll('.file').length})"))

Eval "document.querySelectorAll('.tab')[1].click()" | Out-Null
Start-Sleep -Milliseconds 600
Write-Output ('stats: ' + (Eval "document.getElementById('statsText').textContent"))

Eval "document.querySelectorAll('.tab')[2].click()" | Out-Null
Start-Sleep -Seconds 1
Write-Output ('log-tail: ' + (Eval "document.getElementById('logText').textContent.slice(-260)"))

# 截图留档
SaveShot 


$script:socket.CloseAsync([System.Net.WebSockets.WebSocketCloseStatus]::NormalClosure, 'done', [System.Threading.CancellationToken]::None).Wait()
