'use strict';

// ---------- 启动错误捕获 ----------
const path = require('node:path');
const fs = require('node:fs');
const CRASH_LOG = path.join(__dirname, 'electron_crash.log');
try { fs.writeFileSync(CRASH_LOG, `[${new Date().toISOString()}] main.js 开始加载\n`, 'utf-8'); } catch {}
process.on('uncaughtException', (e) => {
  try { fs.appendFileSync(CRASH_LOG, `[uncaughtException] ${e.stack || e.message}\n`, 'utf-8'); } catch {}
  console.error('uncaughtException:', e);
});
process.on('unhandledRejection', (e) => {
  try { fs.appendFileSync(CRASH_LOG, `[unhandledRejection] ${e}\n`, 'utf-8'); } catch {}
});
try { fs.appendFileSync(CRASH_LOG, '[OK] 基础模块加载\n', 'utf-8'); } catch {}

const { app, BrowserWindow, ipcMain, dialog, shell } = require('electron');
const { spawn, spawnSync } = require('node:child_process');
const os = require('node:os');
const crypto = require('node:crypto');
try { fs.appendFileSync(CRASH_LOG, `[OK] electron app=${!!app}, BrowserWindow=${!!BrowserWindow}\n`, 'utf-8'); } catch {}

// ---------- Python / yt-dlp / ffmpeg 定位 ----------
// 项目内共享运行时：源码运行取 video\..\runtime，打包运行取 resources\runtime
function runtimePythonCandidates() {
  const roots = [path.join(__dirname, '..', 'runtime')];
  if (process.resourcesPath) roots.push(path.join(process.resourcesPath, 'runtime'));
  try {
    const appPath = app.getAppPath();
    if (appPath) roots.push(path.join(path.dirname(appPath), 'runtime'));
  } catch {}
  return roots.map((root) => path.join(root, 'python', 'python.exe'));
}
function findPython() {
  // 优先项目内共享运行时，全部缺失时才回退系统 Python
  const candidates = [
    ...runtimePythonCandidates(),
    'python',
    'python3',
    path.join(os.homedir(), 'AppData\\Local\\Microsoft\\WindowsApps\\python.exe')
  ];
  for (const c of candidates) {
    const isPath = c.includes('\\') || c.includes('/');
    if (isPath && !fs.existsSync(c)) continue;
    try {
      const r = spawnSync(c, ['--version'], { windowsHide: true, timeout: 4000 });
      if (r.status === 0) return c;
    } catch {}
  }
  return null;
}
function findYtDlp() {
  if (!PYTHON) return null;
  try {
    const r = spawnSync(PYTHON, ['-m', 'yt_dlp', '--version'], { windowsHide: true, timeout: 8000 });
    if (r.status === 0) return r.stdout.toString().trim();
  } catch {}
  return null;
}
function findFFmpeg() {
  const toolsDir = path.join(__dirname, 'tools');
  if (fs.existsSync(toolsDir)) {
    const find = (dir) => {
      for (const f of fs.readdirSync(dir)) {
        const full = path.join(dir, f);
        if (fs.statSync(full).isDirectory()) {
          const r = find(full);
          if (r) return r;
        } else if (f === 'ffmpeg.exe') {
          return full;
        }
      }
      return null;
    };
    const r = find(toolsDir);
    if (r) return r;
  }
  try {
    const r = spawnSync('ffmpeg', ['-version'], { windowsHide: true, timeout: 5000 });
    if (r.status === 0) return 'ffmpeg';
  } catch {}
  return null;
}

const PYTHON = findPython();
try { fs.appendFileSync(CRASH_LOG, `[OK] python=${PYTHON || 'not found'}\n`, 'utf-8'); } catch {}
const FFMPEG = findFFmpeg();
const DOWNLOADS_DIR = path.join(__dirname, 'downloads');
if (!fs.existsSync(DOWNLOADS_DIR)) fs.mkdirSync(DOWNLOADS_DIR, { recursive: true });

// ---------- Playwright 浏览器：优先 runtime 内置，缺失时再让 playwright 自动下载到系统 ----------
function findPlaywrightBrowsers() {
  // 跟 runtimePythonCandidates 同一组 roots，保证源码态 / 打包态都能覆盖
  for (const root of runtimePythonCandidates().map((p) => path.dirname(path.dirname(p)))) {
    const browsers = path.join(root, 'ms-playwright');
    if (fs.existsSync(browsers) && fs.readdirSync(browsers).length > 0) return browsers;
  }
  return null;
}
const PW_BROWSERS = findPlaywrightBrowsers();
if (PW_BROWSERS) {
  process.env.PLAYWRIGHT_BROWSERS_PATH = PW_BROWSERS;
  try { fs.appendFileSync(CRASH_LOG, `[OK] playwright browsers=${PW_BROWSERS}\n`, 'utf-8'); } catch {}
} else {
  try { fs.appendFileSync(CRASH_LOG, '[WARN] no bundled playwright browsers, will auto-download on first use\n', 'utf-8'); } catch {}
}

// ---------- 窗口 ----------
let mainWindow = null;
function createWindow() {
  const w = 960, h = 760;
  const screenW = 1920; // 用默认，Electron 会自己取
  mainWindow = new BrowserWindow({
    width: w, height: h,
    minWidth: 860, minHeight: 680,
    backgroundColor: '#121419',
    titleBarStyle: 'hidden',
    frame: false,
    show: false,
    icon: path.join(__dirname, 'src', 'renderer', 'assets', 'icon.ico'),
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: false,
    },
  });
  const htmlPath = path.join(__dirname, 'src', 'renderer', 'index.html');
  try { fs.appendFileSync(CRASH_LOG, `[createWindow] htmlPath=${htmlPath} exists=${fs.existsSync(htmlPath)}\n`, 'utf-8'); } catch {}
  mainWindow.loadFile(htmlPath);
  mainWindow.once('ready-to-show', () => mainWindow.show());
  // 居中
  mainWindow.webContents.once('did-finish-load', () => {
    try { fs.appendFileSync(CRASH_LOG, '[createWindow] did-finish-load OK\n', 'utf-8'); } catch {}
    mainWindow.center();
  });
  mainWindow.webContents.on('did-fail-load', (_e, errCode, errDesc, url) => {
    try { fs.appendFileSync(CRASH_LOG, `[did-fail-load] code=${errCode} desc=${errDesc} url=${url}\n`, 'utf-8'); } catch {}
  });
  mainWindow.webContents.on('render-process-gone', (_e, details) => {
    try { fs.appendFileSync(CRASH_LOG, `[render-process-gone] reason=${details.reason} exitCode=${details.exitCode}\n`, 'utf-8'); } catch {}
  });
  // Console 重定向到文件（捕获 app.js 错误）
  mainWindow.webContents.on('console-message', (_e, level, msg, line, source) => {
    try {
      const lvl = ['VERBOSE', 'INFO', 'WARNING', 'ERROR'][level] || 'LOG';
      fs.appendFileSync(CRASH_LOG, `[renderer:${lvl}] ${source}:${line}  ${msg}\n`, 'utf-8');
    } catch {}
  });
}

app.whenReady().then(() => {
  try { fs.appendFileSync(CRASH_LOG, '[app.whenReady] 开始创建窗口\n', 'utf-8'); } catch {}
  createWindow();
  try { fs.appendFileSync(CRASH_LOG, '[app.whenReady] createWindow 返回\n', 'utf-8'); } catch {}
  app.on('activate', () => {
    if (BrowserWindow.getAllWindows().length === 0) createWindow();
  });
});
app.on('window-all-closed', () => {
  try { fs.appendFileSync(CRASH_LOG, '[window-all-closed] 应用退出\n', 'utf-8'); } catch {}
  app.quit();
});
app.on('before-quit', () => {
  try { fs.appendFileSync(CRASH_LOG, '[before-quit]\n', 'utf-8'); } catch {}
});
app.on('will-quit', () => {
  try { fs.appendFileSync(CRASH_LOG, '[will-quit]\n', 'utf-8'); } catch {}
});

// ---------- 系统菜单 / 外部打开 ----------
ipcMain.handle('app:minimize', () => mainWindow?.minimize());
ipcMain.handle('app:maximize', () => {
  if (!mainWindow) return;
  if (mainWindow.isMaximized()) mainWindow.unmaximize(); else mainWindow.maximize();
});
ipcMain.handle('app:close', () => mainWindow?.close());
// ---------- Cookie 缓存 ----------
const COOKIE_CACHE = path.join(__dirname, 'cookie_cache.json');
function loadCookieCache() {
  try {
    if (!fs.existsSync(COOKIE_CACHE)) return null;
    const raw = fs.readFileSync(COOKIE_CACHE, 'utf-8');
    const data = JSON.parse(raw);
    // 验证 cookies_txt 文件还在
    if (data.cookiesTxt && !fs.existsSync(data.cookiesTxt)) return null;
    return data;
  } catch { return null; }
}

ipcMain.handle('app:status', () => {
  const cache = loadCookieCache();
  return {
    python: !!PYTHON, pythonPath: PYTHON,
    ytdlp: findYtDlp(), ffmpeg: FFMPEG,
    downloadsDir: DOWNLOADS_DIR,
    cookieCache: cache ? {
      hasLogin: cache.hasLogin === true,
      importedAt: cache.importedAt || 0,
      earliestExpires: cache.earliestExpires || 0,
      cookiesTxt: cache.cookiesTxt || null,
      loginStatus: cache.loginStatus || {},
      ok: cache.ok || 0,
      total: cache.total || 0,
    } : null,
  };
});
ipcMain.handle('dialog:pickDir', async () => {
  const r = await dialog.showOpenDialog(mainWindow, { properties: ['openDirectory'] });
  return r.canceled ? null : r.filePaths[0];
});
ipcMain.handle('shell:open', (_e, p) => p && shell.openPath(p));

// ---------- 浏览器进程杀/扫 ----------
const BROWSER_PROCESS_MAP = {
  chrome: ['chrome.exe', 'chromex.exe'],
};
function killBrowser(_browser) {
  // 只杀 Chrome（EDGE 已移除）
  const names = BROWSER_PROCESS_MAP.chrome;
  let killed = 0;
  for (const n of names) {
    try { spawnSync('taskkill', ['/F', '/IM', n], { windowsHide: true, timeout: 8000 }); killed++; }
    catch {}
  }
  return killed;
}

// ---------- Cookie 扫描：spawn Python ----------
const SCAN_SCRIPT = path.join(__dirname, 'scan_cookies.py');

function scanBrowserCookies(browser) {
  if (!PYTHON) return { error: 'Python 未找到' };
  try {
    const r = spawnSync(PYTHON, [SCAN_SCRIPT, browser], {
      windowsHide: true, timeout: 30000, encoding: 'utf-8',
    });
    if (r.status !== 0) {
      return { error: (r.stderr || r.stdout || '扫描失败').trim().slice(0, 200) };
    }
    const out = (r.stdout || '').trim();
    const data = JSON.parse(out);
    if (data.error) return { error: data.error };
    return { result: data };
  } catch (e) {
    return { error: e.message };
  }
}

ipcMain.handle('cookies:killBrowser', (_e, browser) => killBrowser(browser));
ipcMain.handle('cookies:scan', (_e, browser) => scanBrowserCookies(browser));

// ---------- yt-dlp 下载 ----------
let activeProcess = null;
let activeDoneCb = null;

// ---------- 日志翻译：yt-dlp 英文 → 中文 ----------
const LOG_TRANSLATIONS = [
  [/\[BiliBili\]/g, '【B站】'],
  [/\[Douyin\]/g, '【抖音】'],
  [/\[info\]\s*/g, ''],
  [/\[download\]\s*/g, ''],
  [/\[Merger\]\s*/g, ''],
  [/\[ffmpeg\]\s*/g, ''],
  [/\[youtube\]\s*/g, '【YouTube】'],
  [/\[generic\]\s*/g, '【通用】'],

  [/Downloading webpage/g, '正在获取网页...'],
  [/Extracting videos in anthology/g, '正在解析合集...'],
  [/Downloading wbi sign/g, '正在获取签名...'],
  [/Downloading video formats/g, '正在获取视频格式...'],
  [/Extracting chapters/g, '正在提取章节...'],
  [/Extracting URL/g, '正在解析链接'],
  [/Downloading 1 format/g, '下载 1 个格式'],
  [/Merging formats/g, '正在合并视频和音频'],
  [/Deleting original file/g, '清理临时文件'],
  [/Destination:/g, '保存路径：'],
  [/Destination/g, '保存路径'],

  [/you have to become a premium member/g, '需要开通大会员'],
  [/premium member/g, '大会员'],
  [/need cookies/g, '需要导入 Cookie'],
  [/Required format is not available/g, '请求的格式不可用'],
  [/use --list-formats/g, '可用格式请用 --list-formats 查看'],

  [/ERROR:\s*/gi, '❌ '],
  [/WARNING:\s*/gi, '⚠️ '],

  [/of\s+([\d.]+[KMG]?[i]?B)\s+in/g, '的 $1，'],
  [/at\s+([\d.]+[KMG]iB\/s)/g, '速度 $1'],
  [/ETA\s+(\d+:\d+)/g, '剩余 $1'],

  [/(\d{1,3}\.\d)% of\s+([\d.]+[KMG]?[i]?B)/g, '$1%  进度 $2'],
];

function translateLog(text) {
  let s = text.toString().trim();
  for (const [re, zh] of LOG_TRANSLATIONS) {
    s = s.replace(re, zh);
  }
  // 清理明显的英文残余
  s = s.replace(/pass -k to keep/, '（可加 -k 保留原文件）');
  return s;
}

// 异步解析短链（HTTP HEAD 跟随重定向）
async function resolveShortUrl(shortUrl) {
  return new Promise((resolve) => {
    try {
      const https = require('https');
      const http = require('http');
      const { URL } = require('url');
      const u = new URL(shortUrl);
      const client = u.protocol === 'https:' ? https : http;
      const req = client.request({
        method: 'HEAD', hostname: u.hostname, path: u.pathname + u.search,
        headers: { 'User-Agent': 'Mozilla/5.0 Chrome/131.0.0.0' },
      }, (res) => {
        const loc = res.headers.location;
        if (loc) {
          // 递归跟随（最多 5 层）
          if (res.statusCode >= 300 && res.statusCode < 400) {
            resolveShortUrl(new URL(loc, shortUrl).href).then(resolve);
          } else {
            resolve(new URL(loc, shortUrl).href);
          }
        } else {
          resolve(shortUrl);
        }
      });
      req.on('error', () => resolve(shortUrl));
      req.setTimeout(5000, () => { req.destroy(); resolve(shortUrl); });
      req.end();
    } catch { resolve(shortUrl); }
  });
}

// 同步快速判断是否短链
function isShortLink(url) {
  if (!url) return false;
  const shortHosts = ['b23.tv', 'v.douyin.com', 'v.kuaishou.com', 'v.ks.com', 'xhslink.com', 'bcy.net', 'm.b23.tv'];
  try {
    const u = new URL(url);
    return shortHosts.some(h => u.hostname === h || u.hostname.endsWith('.' + h));
  } catch { return false; }
}

function normalizeUrl(raw) {
  if (!raw || typeof raw !== 'string') return raw;
  let url = raw.trim();
  try {
    const u = new URL(url);

    // === B站 ===
    if (u.hostname.includes('bilibili.com')) {
      // /video/BVxxx 已经是标准格式，不动
      // /video/avxxx /video/BVxxx?p=2 都识别
      return url;
    }

    // === 抖音 ===
    if (u.hostname.includes('douyin.com')) {
      // jingxuan?modal_id=xxx → /video/xxx
      const modalId = u.searchParams.get('modal_id');
      if (modalId) return `https://www.douyin.com/video/${modalId}`;
      // share/video/xxx, /note/xxx, /discover?modal_id=xxx
      const idMatch = url.match(/(?:video|note|share\/video)\/(\d+)/);
      if (idMatch) return `https://www.douyin.com/video/${idMatch[1]}`;
      const discoverId = u.searchParams.get('modal_id') || u.searchParams.get('item_id');
      if (discoverId) return `https://www.douyin.com/video/${discoverId}`;
    }

    // === 快手 ===
    if (u.hostname.includes('kuaishou.com') || u.hostname.includes('ks.com')) {
      // 分享短链可能带 redirect，保留原样让 Playwright 处理
      // 但如果是 www.kuaishou.com/photo/xxx 已经是标准格式
      const idMatch = url.match(/(?:short-video|photo|w|video)\/([A-Za-z0-9]+)/);
      if (idMatch && !url.includes('short-video/')) {
        return `https://www.kuaishou.com/short-video/${idMatch[1]}`;
      }
      return url;
    }

    // === 小红书 ===
    if (u.hostname.includes('xiaohongshu.com')) {
      // 分享短链 /discovery/item/{id} 和标准 /explore/{id} 都识别
      const idMatch = url.match(/(?:explore|discovery\/item|note\/|user\/profile\/[^/]+\/note)\/([A-Za-z0-9]+)/);
      if (idMatch) {
        // 统一转成 /explore/{id} 标准格式（Playwright 直接加载）
        const id = idMatch[1];
        const xsecMatch = url.match(/xsec_token=[^&]+/);
        const xsrcMatch = url.match(/xsec_source=[^&]+/);
        const params = [xsecMatch, xsrcMatch].filter(Boolean).join('&');
        return `https://www.xiaohongshu.com/explore/${id}${params ? '?' + params : ''}`;
      }
      return url;
    }

    return url;
  } catch {
    return raw;
  }
}

// 每个链接单独一个文件夹：文件夹名 = 视频名（去掉扩展名），非法字符清洗
function safeFolderName(s) {
  const t = String(s || '')
    .replace(/[\\/:*?"<>|\r\n\t]/g, '')
    .replace(/\s+/g, ' ')
    .trim()
    .slice(0, 50);
  return t.replace(/[. ]+$/, '').trim();
}

function buildYtDlpArgs({ url, quality, outDir, subs, cookiesFromBrowser, ffmpegPath }) {
  const args = ['-m', 'yt_dlp', '--no-warnings', '--newline'];
  if (ffmpegPath) args.push('--ffmpeg-location', path.dirname(ffmpegPath));
  if (cookiesFromBrowser) args.push('--cookies-from-browser', cookiesFromBrowser);
  if (subs) args.push('--write-sub', '--write-auto-sub', '--sub-langs', 'zh-CN,zh-Hans,en');

  const fmt = 'bestvideo+bestaudio/best';
  args.push('-f', fmt);
  args.push('-o', path.join(outDir, '%(title)s [%(id)s]', '%(title)s [%(id)s].%(ext)s'));
  args.push(url);
  return args;
}

ipcMain.handle('download:start', async (_e, job) => {
  // 返回 jobId，后续通过 download:progress / download:done 推送
  return new Promise((resolve) => {
    // 先降级质量探测，逐步尝试
    const qualities = [
      { label: '1080p60', fmt: 'bestvideo[height<=1080][fps>=58]+bestaudio/best[height<=1080][fps>=58]' },
      { label: '1080p',  fmt: 'bestvideo[height<=1080]+bestaudio/best[height<=1080]' },
      { label: '720p',   fmt: 'bestvideo[height<=720]+bestaudio/best[height<=720]' },
      { label: '480p',   fmt: 'bestvideo[height<=480]+bestaudio/best[height<=480]' },
      { label: '360p',   fmt: 'bestvideo[height<=360]+bestaudio/best[height<=360]' },
    ];
    const { urls, outDir, quality, subs, cookiesFromBrowser } = job;
    let idx = 0; let allDone = []; let stopped = false;
    // 只有真的把 Cookie 传给了下载器才在总结里说“已使用 Cookie”
    let cookieActuallyUsed = false;

    function processOne() {
      if (idx >= urls.length) {
        mainWindow.webContents.send('download:allDone', {
          success: allDone.filter(x => x.success).length,
          fail: allDone.filter(x => !x.success).length,
          total: allDone.length,
          results: allDone,
          cookieUsed: cookieActuallyUsed,
        });
        resolve(allDone); return;
      }
      if (stopped) { resolve(allDone); return; }
      const url = urls[idx++];
      tryQualityLoop(url, 0);
    }

    async function tryQualityLoop(url, qIdx) {
      if (stopped) { processOne(); return; }
      let resolvedUrl = url;
      if (isShortLink(url)) {
        mainWindow.webContents.send('download:log', { url, text: '  🔗 解析分享短链...', kind: 'dim' });
        resolvedUrl = await resolveShortUrl(url);
        mainWindow.webContents.send('download:log', { url, text: `  ✅ 短链 → ${resolvedUrl.length > 80 ? resolvedUrl.slice(0, 77) + '...' : resolvedUrl}`, kind: 'dim' });
      }
      const q = qualities[qIdx];
      const normUrl = normalizeUrl(resolvedUrl);

      // === 网页抓取：通用 Playwright 扫描 ===
      if (job.platform === 'web') {
        return tryWebScan(normUrl, url);
      }

      // === 抖音 / 快手 / 小红书：走 Playwright（yt-dlp 反爬）===
      if (normUrl.includes('douyin.com') || normUrl.includes('kuaishou.com') || normUrl.includes('ks.com') || normUrl.includes('xiaohongshu.com')) {
        return tryPlaywrightParse(normUrl, url);
      }

      const args = ['-m', 'yt_dlp', '--no-warnings', '--newline'];
      if (FFMPEG) args.push('--ffmpeg-location', path.dirname(FFMPEG));
      // ✅ 优先用我们自己导出的 cookies.txt（已解密），避免 yt-dlp 碰 v20 加密
      if (job.cookiesTxt && fs.existsSync(job.cookiesTxt)) {
        args.push('--cookies', job.cookiesTxt);
        cookieActuallyUsed = true;
      } else if (cookiesFromBrowser) {
        args.push('--cookies-from-browser', cookiesFromBrowser);
        cookieActuallyUsed = true;
      }
      // ⚡ 多线程加速：yt-dlp 并发分片下载（HLS/DASH）
      const threads = job.threadCount || 8;
      args.push('--concurrent-fragments', String(Math.min(threads, 16)));
      // 抖音反爬：加浏览器 UA + Referer
      if (normUrl.includes('douyin.com')) {
        args.push('--user-agent', 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36');
        args.push('--referer', 'https://www.douyin.com/');
      }
      if (subs) args.push('--write-sub', '--write-auto-sub', '--sub-langs', 'zh-CN,zh-Hans,en');
      args.push('-f', q.fmt);
      args.push('-o', path.join(outDir, '%(title)s [%(id)s]', '%(title)s [%(id)s].%(ext)s'));
      args.push(normUrl);

      mainWindow.webContents.send('download:log', { url, text: `  尝试画质: ${q.label}` });

      activeProcess = spawn(PYTHON, args, {
        windowsHide: true,
        env: { ...process.env, PYTHONIOENCODING: 'utf-8', PYTHONUTF8: '1' },
      });
      let outBuf = ''; let errBuf = '';
      let lineBuf = ''; // stdout 行缓冲，防止 yt-dlp 进度行被 chunk 切断

      activeProcess.stdout.on('data', d => {
        const s = d.toString('utf-8'); outBuf += s;
        lineBuf += s;
        // 按 \n 切行，只处理完整行
        let idx;
        while ((idx = lineBuf.indexOf('\n')) !== -1) {
          const line = lineBuf.slice(0, idx).trim();
          lineBuf = lineBuf.slice(idx + 1);
          if (!line) continue;
          processYtDlpLine(line);
        }
      });

      // 行处理函数：区分进度行 vs 普通日志行
      function processYtDlpLine(line) {
        // 进度行: [download]  3.7% of 870.79MiB at 41.89MiB/s ETA 00:20
        // 注意单位可以是 KB/MB/GB/KiB/MiB/GiB（两个字符在 B 前）
        const pctMatch = line.match(/(\d+\.?\d*)%\s+of\s+[\d.]+\s*[KMG]?i?B/);
        if (pctMatch) {
          const pct = parseFloat(pctMatch[1]);
          let speedMBps = 0;
          const speedMatch = line.match(/at\s+([\d.]+)\s*([KMG]?i?B\/s)/);
          if (speedMatch) {
            const raw = parseFloat(speedMatch[1]);
            const unit = speedMatch[2];
            speedMBps = raw;
            if (unit.startsWith('K')) speedMBps = raw / 1024;
            else if (unit.startsWith('G')) speedMBps = raw * 1024;
          }
          const threads = job.threadCount || 8;
          const labelParts = [q.label];
          if (threads > 1) labelParts.push(`⚡${threads}`);
          if (speedMBps > 0) labelParts.push(`${speedMBps.toFixed(1)}MB/s`);
          mainWindow.webContents.send('download:progress', { url, pct, label: labelParts.join('  ') });
          return;
        }
        // 非进度行 → 日志（但过滤掉只有 0% 的空转行，避免刷屏）
        mainWindow.webContents.send('download:log', { url, text: '  ' + translateLog(line) });
      }
      activeProcess.stderr.on('data', d => {
        const s = d.toString('utf-8'); errBuf += s;
        if (s.includes('会员') || s.includes('premium') || s.includes('need cookies') || s.includes('login')) {
          mainWindow.webContents.send('download:log', { url, text: '  ℹ️ 检测到大会员/登录限制', kind: 'warn' });
        }
        mainWindow.webContents.send('download:log', { url, text: '  ' + translateLog(s), kind: 'dim' });
      });
      activeProcess.on('close', code => {
        // flush 行缓冲里最后一段（可能没有 \n 结尾）
        if (lineBuf.trim()) processYtDlpLine(lineBuf.trim());
        lineBuf = '';
        const fullErr = outBuf + errBuf;
        if (stopped) { activeProcess = null; allDone.push({ url, success: false, reason: '用户停止' }); processOne(); return; }
        const isPremiumLocked = /会员|premium|need cookies|login|1080P 60帧|4K|解锁/.test(fullErr);

        if (code === 0) {
          mainWindow.webContents.send('download:done', { url, success: true, msg: `下载完成 (画质: ${q.label})`, quality: q.label });
          allDone.push({ url, success: true, quality: q.label, premiumLocked: false });
          activeProcess = null; processOne();
        } else if (qIdx < qualities.length - 1 && (isPremiumLocked || code !== 0)) {
          mainWindow.webContents.send('download:log', { url, text: `  ${q.label} 失败，降级尝试...`, kind: 'warn' });
          activeProcess = null; tryQualityLoop(url, qIdx + 1);
        } else {
          const hint = isPremiumLocked ? '（账号不是大会员）' : '';
          mainWindow.webContents.send('download:done', { url, success: false, msg: `全部画质失败${hint}`, premiumLocked: isPremiumLocked });
          allDone.push({ url, success: false, premiumLocked: isPremiumLocked });
          activeProcess = null; processOne();
        }
      });
    }

    // === 通用网页扫描 ===
    async function tryWebScan(normUrl, origUrl) {
      if (stopped) { processOne(); return; }
      mainWindow.webContents.send('download:log', { url: origUrl, text: `  🎭 Playwright 扫描网页视频...` });

      const webScript = path.join(__dirname, 'playwright_web_scan.py');
      const args = [webScript, normUrl, outDir];
      if (job.cookiesTxt && fs.existsSync(job.cookiesTxt)) {
        args.push('--cookies', job.cookiesTxt);
        cookieActuallyUsed = true;
      }
      const grabImages = !!job.images;
      const imgMinW = Math.max(1, Math.min(20000, parseInt(job.imagesMinW, 10) || 340));
      const imgMinH = Math.max(1, Math.min(20000, parseInt(job.imagesMinH, 10) || 185));
      if (grabImages) {
        args.push('--images', '--min-w', String(imgMinW), '--min-h', String(imgMinH));
        mainWindow.webContents.send('download:log', { url: origUrl, text: `  🖼 图片过滤条件：宽 > ${imgMinW}px、高 > ${imgMinH}px`, kind: 'dim' });
      }

      let out = '';
      let errBuf = '';
      await new Promise((resolve) => {
        const proc = spawn(PYTHON, args, { windowsHide: true, env: { ...process.env, PYTHONIOENCODING: 'utf-8' } });
        const scanTimeout = grabImages ? 300000 : 180000;
        const killTimer = setTimeout(() => {
          mainWindow.webContents.send('download:log', { url: origUrl, text: `  ⏱ 扫描超时（${scanTimeout / 1000}s），已中止`, kind: 'warn' });
          try { proc.kill(); } catch {}
        }, scanTimeout);
        proc.stdout.on('data', (d) => { out += d.toString(); });
        proc.stderr.on('data', (d) => {
          const t = d.toString();
          errBuf += t;
          for (const line of t.split(/\r?\n/)) {
            const s = line.trim();
            if (s.startsWith('[WEB]')) {
              mainWindow.webContents.send('download:log', { url: origUrl, text: '  ' + s.slice(5), kind: 'dim' });
            } else if (s.startsWith('[IMG]')) {
              mainWindow.webContents.send('download:log', { url: origUrl, text: '  ' + s, kind: 'dim' });
            } else if (s.startsWith('[PW]')) {
              mainWindow.webContents.send('download:log', { url: origUrl, text: '  ' + s, kind: 'dim' });
            }
          }
        });
        proc.on('close', () => { clearTimeout(killTimer); resolve(); });
        proc.on('error', () => { clearTimeout(killTimer); resolve(); });
      });

      const explainScanFailure = () => {
        const last = (errBuf.trim().split(/\r?\n/).filter(Boolean).slice(-2).join(' | ') || out.trim().slice(-200) || '').trim();
        return last.slice(0, 300);
      };

      let result;
      try { result = JSON.parse(out.trim().split('\n').pop()); } catch {
        const detail = explainScanFailure() || '扫描进程没有返回结果';
        mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `扫描失败: ${detail}` });
        allDone.push({ url: origUrl, success: false, reason: detail });
        processOne(); return;
      }

      // 图片结果统一汇报（勾选了“下载图片”才存在）
      const logImages = (r) => {
        const im = r && r.images;
        if (!im) return;
        if (im.error) {
          mainWindow.webContents.send('download:log', { url: origUrl, text: `  🖼 图片：${im.error}`, kind: 'warn' });
          return;
        }
        if (im.downloaded > 0) {
          const mb = (im.bytes / 1048576).toFixed(1);
          mainWindow.webContents.send('download:log', { url: origUrl, text: `  🖼 图片：下载 ${im.downloaded} 张（${mb}MB），已过滤 ${im.filtered} 张（广告/图标/宽≤${imgMinW}或高≤${imgMinH}/重复）` });
          mainWindow.webContents.send('download:log', { url: origUrl, text: `     保存到 ${im.dir}`, kind: 'dim' });
        } else {
          mainWindow.webContents.send('download:log', { url: origUrl, text: `  🖼 图片：页面共 ${im.found} 张，均被判为广告/图标/尺寸不足（需宽 > ${imgMinW}、高 > ${imgMinH}）/重复，未下载`, kind: 'dim' });
        }
      };

      if (!result.success || !result.videos || result.videos.length === 0) {
        logImages(result);
        const imgCount = (result.images && result.images.downloaded) || 0;
        if (imgCount > 0) {
          // 没有视频但图片抓到了：如实算完成，不让用户觉得白跑
          mainWindow.webContents.send('download:done', { url: origUrl, success: true, msg: `未找到可下载的视频，已下载 ${imgCount} 张图片` });
          allDone.push({ url: origUrl, success: true, reason: '仅图片' });
          processOne(); return;
        }
        const detail = (result.error || '页面里没有找到可下载的视频').toString().slice(0, 300);
        mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `扫描失败: ${detail}` });
        allDone.push({ url: origUrl, success: false, reason: detail });
        processOne(); return;
      }

      logImages(result);

      // 过滤垃圾：跳过 0p 非 m3u8（通常是分片/空壳 URL）
      const videos = result.videos.filter(v => v.kind === 'm3u8' || v.resolution > 0 || v.url.includes('.mp4') || v.url.includes('.webm'));
      if (videos.length === 0) {
        mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: '扫描到的都是分片文件，没有完整视频' });
        allDone.push({ url: origUrl, success: false, reason: '扫描到的都是分片文件' });
        processOne(); return;
      }
      mainWindow.webContents.send('download:log', { url: origUrl, text: `  ✅ 发现 ${videos.length} 个视频资源，开始批量下载...` });

      let successCount = 0;
      // 用页面标题做基础名，清洗掉非法字符
      const rawBase = result.pageTitle || new URL(normUrl).hostname;
      const safeBase = safeFolderName(rawBase) || 'page';
      // 每个链接一个文件夹：文件夹名与视频名一致；图片脚本已保存在同一文件夹里
      const pageDir = (result.images && result.images.dir) || path.join(outDir, safeBase);
      fs.mkdirSync(pageDir, { recursive: true });

      for (let i = 0; i < videos.length; i++) {
        if (stopped) break;
        const v = videos[i];
        const ext = v.kind === 'm3u8' ? '.mp4' : (v.url.match(/\.(\w{2,5})(?:\?|$)/)?.[1] || 'mp4');
        const finalExt = (ext === 'mp4' || ext === '.mp4') ? '.mp4' : '.' + ext;
        const fname = videos.length === 1 ? `${safeBase}${finalExt}` : `${safeBase}-${i+1}${finalExt}`;
        const fpath = path.join(pageDir, fname);
        mainWindow.webContents.send('download:log', { url: origUrl, text: `  📥 [${i+1}/${videos.length}] ${v.kind} ${v.resolution}p → ${fname}` });

        try {
          if (v.kind === 'm3u8') {
            // ffmpeg 抓 m3u8
            await new Promise((resolve, reject) => {
              const ffmpegArgs = ['-y', '-i', v.url, '-c', 'copy', '-bsf:a', 'aac_adtstoasc', fpath];
              const fp = spawn(FFMPEG, ffmpegArgs, { windowsHide: true, env: { ...process.env } });
              let eb = '';
              fp.stderr.on('data', (d) => { eb += d.toString('utf-8'); });
              fp.on('close', (code) => { code === 0 ? resolve() : reject(`ffmpeg ${code}`); });
              fp.on('error', reject);
            });
          } else {
            const ext = path.extname(v.url.split('?')[0]) || '.mp4';
            const realPath = ext !== '.mp4' ? fpath.replace(/\.[^.]+$/, ext) : fpath;
            await downloadHttp(v.url, realPath, {
              referer: normUrl,
              threadCount: job.threadCount || 8,
              onProgress: (pct, speedMBps, active, total) => {
                const parts = [`批量${i+1}/${videos.length}`];
                if (active != null) parts.push(`⚡${active}/${total}`);
                if (speedMBps > 0) parts.push(`${speedMBps.toFixed(1)}MB/s`);
                mainWindow.webContents.send('download:progress', { url: origUrl, pct, label: parts.join('  ') });
              },
              onLog: (t) => mainWindow.webContents.send('download:log', { url: origUrl, text: t, kind: 'dim' }),
            });
          }
          successCount++;
          mainWindow.webContents.send('download:log', { url: origUrl, text: `    ✅ 完成`, kind: 'ok' });
        } catch (e) {
          mainWindow.webContents.send('download:log', { url: origUrl, text: `    ❌ ${String(e).slice(0, 60)}`, kind: 'fail' });
        }
      }

      const allOk = successCount > 0 && successCount === videos.length;
      mainWindow.webContents.send('download:done', {
        url: origUrl,
        success: allOk,
        msg: allOk ? `批量完成 ${successCount}/${videos.length}` : `批量下载结束：成功 ${successCount}/${videos.length}`,
      });
      allDone.push({
        url: origUrl,
        success: allOk,
        reason: allOk ? undefined : `成功 ${successCount}/${videos.length}`,
      });
      processOne();

    }

    function tryPlaywrightParse(normUrl, origUrl) {
      let platform = '抖音';
      if (normUrl.includes('kuaishou')) platform = '快手';
      else if (normUrl.includes('xiaohongshu')) platform = '小红书';
      if (stopped) { processOne(); return; }
      mainWindow.webContents.send('download:log', { url: origUrl, text: `  🎭 使用浏览器引擎解析${platform}...` });

      const pwScript = path.join(__dirname, 'playwright_parser.py');
      const pwArgs = [pwScript, normUrl, outDir];
      if (job.cookiesTxt && fs.existsSync(job.cookiesTxt)) {
        pwArgs.push('--cookies', job.cookiesTxt);
        cookieActuallyUsed = true;
      }

      activeProcess = spawn(PYTHON, pwArgs, { windowsHide: true, env: { ...process.env, PYTHONIOENCODING: 'utf-8' } });
      let pwOut = '';

      activeProcess.stdout.on('data', d => { pwOut += d.toString('utf-8'); });
      activeProcess.stderr.on('data', d => {
        const line = d.toString().trim();
        if (line.startsWith('[PW]')) {
          mainWindow.webContents.send('download:log', { url: origUrl, text: '  ' + line, kind: 'dim' });
        }
      });

      activeProcess.on('close', code => {
        if (stopped) { activeProcess = null; allDone.push({ url: origUrl, success: false, reason: '用户停止' }); processOne(); return; }
        activeProcess = null;

        try {
          const pwResult = JSON.parse(pwOut.trim().split('\n').pop());
          if (pwResult.success && pwResult.videoUrl) {
            // 按平台选 referer
            const referers = { '抖音': 'https://www.douyin.com/', '快手': 'https://www.kuaishou.com/', '小红书': 'https://www.xiaohongshu.com/' };
            const referer = referers[platform] || 'https://www.douyin.com/';
            // 读 cookies 文件转 Cookie header
            let cookieHeader = '';
            if (job.cookiesTxt && fs.existsSync(job.cookiesTxt)) {
              try {
                const cookieLines = fs.readFileSync(job.cookiesTxt, 'utf-8').split('\n');
                const cookiePairs = [];
                for (const line of cookieLines) {
                  if (line.startsWith('#') || !line.trim()) continue;
                  const parts = line.trim().split('\t');
                  if (parts.length < 7) continue;
                  cookiePairs.push(`${parts[5]}=${parts[6]}`);
                }
                cookieHeader = cookiePairs.join('; ');
              } catch {}
            }
            const dlOptions = {
              referer,
              cookie: cookieHeader || undefined,
              threadCount: job.threadCount || 8,
              onLog: (t) => mainWindow.webContents.send('download:log', { url: origUrl, text: t, kind: 'dim' }),
            };

            const awemeId = pwResult.awemeId || 'video';
            const safeTitle = (pwResult.title || '').replace(/[\\/:*?"<>|\r\n\t]/g, '').replace(/\s+/g, ' ').trim().slice(0, 30);
            const videoPrefix = platform;
            const videoName = safeTitle ? `${videoPrefix}_${awemeId}_${safeTitle}.mp4` : `${videoPrefix}_${awemeId}.mp4`;
            const itemDir = path.join(outDir, videoName.replace(/\.[^.]+$/, ''));
            fs.mkdirSync(itemDir, { recursive: true });
            const finalPath = path.join(itemDir, videoName);
            const tempDir = path.join(itemDir, `_dl_${awemeId}`);
            fs.mkdirSync(tempDir, { recursive: true });

            const videoTemp = path.join(tempDir, 'video.mp4');
            const audioTemp = path.join(tempDir, 'audio.m4a');

            mainWindow.webContents.send('download:log', { url: origUrl, text: '  📥 下载视频轨...' });
            const dlVideo = downloadHttp(pwResult.videoUrl, videoTemp, {
              ...dlOptions,
              onProgress: (pct, speedMBps, active, total) => {
                const parts = ['视频'];
                if (active != null) parts.push(`⚡${active}/${total}`);
                if (speedMBps > 0) parts.push(`${speedMBps.toFixed(1)}MB/s`);
                mainWindow.webContents.send('download:progress', { url: origUrl, pct, label: parts.join('  ') });
              },
            });

            let dlAudio = Promise.resolve(null);
            if (pwResult.audioUrl) {
              mainWindow.webContents.send('download:log', { url: origUrl, text: '  📥 下载音频轨...' });
              dlAudio = downloadHttp(pwResult.audioUrl, audioTemp, {
                ...dlOptions,
                onProgress: (pct, speedMBps, active, total) => {
                  const parts = ['音频'];
                  if (active != null) parts.push(`⚡${active}/${total}`);
                  if (speedMBps > 0) parts.push(`${speedMBps.toFixed(1)}MB/s`);
                  mainWindow.webContents.send('download:progress', { url: origUrl, pct, label: parts.join('  ') });
                },
              });
            }

            Promise.all([dlVideo, dlAudio]).then(() => {
              if (pwResult.audioUrl && FFMPEG) {
                mainWindow.webContents.send('download:log', { url: origUrl, text: '  🔨 ffmpeg 合成音视频...' });
                const args = ['-y', '-i', videoTemp, '-i', audioTemp, '-c', 'copy', '-map', '0:v:0', '-map', '1:a:0', finalPath];
                const ffmpeg = spawn(FFMPEG, args, { windowsHide: true, env: { ...process.env } });
                let ffmpegErr = '';
                ffmpeg.stderr.on('data', d => { ffmpegErr += d.toString('utf-8'); });
                ffmpeg.on('close', code => {
                  if (code === 0 && fs.existsSync(finalPath) && fs.statSync(finalPath).size > 1000) {
                    mainWindow.webContents.send('download:done', { url: origUrl, success: true, msg: `下载完成 (画质: MP4)` });
                    allDone.push({ url: origUrl, success: true });
                  } else {
                    mainWindow.webContents.send('download:log', { url: origUrl, text: `  ⚠️ ffmpeg 合成失败(code=${code})，尝试直接合成...`, kind: 'dim' });
                    // fallback: 用 concat demuxer 或者直接 video 文件
                    try {
                      if (fs.existsSync(videoTemp) && fs.statSync(videoTemp).size > 1000) {
                        fs.copyFileSync(videoTemp, finalPath);
                      } else {
                        mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `下载失败: video 文件为空` });
                        allDone.push({ url: origUrl, success: false });
                        try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
                        processOne();
                        return;
                      }
                    } catch (e) {
                      mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `文件写入失败: ${e}` });
                      allDone.push({ url: origUrl, success: false });
                      try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
                      processOne();
                      return;
                    }
                    mainWindow.webContents.send('download:done', { url: origUrl, success: true, msg: `下载完成 (无音频轨)` });
                    allDone.push({ url: origUrl, success: true });
                  }
                  try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
                  processOne();
                });
                ffmpeg.on('error', err => {
                  mainWindow.webContents.send('download:log', { url: origUrl, text: `  ⚠️ ffmpeg 启动失败: ${err.message}`, kind: 'dim' });
                  try {
                    if (fs.existsSync(videoTemp)) fs.copyFileSync(videoTemp, finalPath);
                  } catch {}
                  try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
                  mainWindow.webContents.send('download:done', { url: origUrl, success: !!fs.existsSync(finalPath), msg: fs.existsSync(finalPath) ? `下载完成` : `下载失败` });
                  allDone.push({ url: origUrl, success: fs.existsSync(finalPath) });
                  processOne();
                });
              } else {
                // 没有独立音频轨——直接用 video
                try { fs.copyFileSync(videoTemp, finalPath); fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
                mainWindow.webContents.send('download:done', { url: origUrl, success: true, msg: `下载完成 (画质: MP4)` });
                allDone.push({ url: origUrl, success: true });
                processOne();
              }
            }).catch(err => {
              try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
              mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `下载失败: ${err}` });
              allDone.push({ url: origUrl, success: false });
              processOne();
            });
          } else {
            const err = pwResult.error || 'Playwright 未找到视频 URL';
            mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `抖音下载失败: ${err}` });
            allDone.push({ url: origUrl, success: false });
            processOne();
          }
        } catch (e) {
          mainWindow.webContents.send('download:done', { url: origUrl, success: false, msg: `Playwright 解析失败: ${e}` });
          allDone.push({ url: origUrl, success: false });
          processOne();
        }
      });
    }

    // ---------- 工具：构建基础 headers（每个线程独立副本） ----------
    function baseHeaders(options, extra = {}) {
      const h = {
        'User-Agent': 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36',
        'Referer': options.referer || 'https://www.douyin.com/',
        'Accept': '*/*',
        'Accept-Language': 'zh-CN,zh;q=0.9',
        ...extra,
      };
      if (options.cookie) h['Cookie'] = options.cookie;
      return h;
    }

    // ---------- Range 探测：发送 Range: bytes=0-0 看是否返回 206 ----------
    function probeRange(url, options) {
      return new Promise((resolve) => {
        const https = require('https');
        const http = require('http');
        const { URL } = require('url');
        const u = new URL(url);
        const client = u.protocol === 'https:' ? https : http;
        const headers = baseHeaders(options, { 'Range': 'bytes=0-0' });

        const req = client.get({
          method: 'GET',
          hostname: u.hostname,
          path: u.pathname + u.search,
          headers,
        }, (res) => {
          // 消耗掉 body 避免连接泄漏
          res.resume();
          const acceptRanges = res.headers['accept-ranges'];
          const contentLength = parseInt(res.headers['content-length'] || '0');

          // 跟随重定向
          if (res.statusCode >= 300 && res.statusCode < 400 && res.headers.location) {
            probeRange(new URL(res.headers.location, url).href, options).then(resolve);
            return;
          }

          // 必须返回 206 Partial Content 才算真正支持 Range
          if (res.statusCode === 206) {
            resolve({
              rangeSupported: true,
              totalSize: contentLength || 0,
              finalUrl: url,
              statusCode: 206,
            });
          } else {
            resolve({
              rangeSupported: false,
              totalSize: contentLength || 0,
              finalUrl: url,
              statusCode: res.statusCode || 200,
            });
          }
        });
        req.on('error', () => resolve({ rangeSupported: false, totalSize: 0, finalUrl: url, statusCode: 0 }));
        req.setTimeout(10000, () => { req.destroy(); resolve({ rangeSupported: false, totalSize: 0, finalUrl: url, statusCode: 0 }); });
      });
    }

    // ---------- 单线程下载（回退路径 + 内部使用） ----------
    function downloadHttpSingle(url, dest, options = {}) {
      return new Promise((resolve, reject) => {
        const https = require('https');
        const http = require('http');
        const { URL } = require('url');
        const fs = require('fs');
        const u = new URL(url);
        const client = u.protocol === 'https:' ? https : http;
        const headers = baseHeaders(options);

        const req = client.get({ hostname: u.hostname, path: u.pathname + u.search, headers }, (res) => {
          if (res.statusCode >= 300 && res.statusCode < 400 && res.headers.location) {
            return downloadHttpSingle(new URL(res.headers.location, url).href, dest, options).then(resolve).catch(reject);
          }
          if (res.statusCode !== 200) { reject(`HTTP ${res.statusCode}`); return; }
          const total = parseInt(res.headers['content-length'] || '0');
          let received = 0;
          let lastUIUpdate = 0;
          let speedWindow = [];
          const startTime = Date.now();
          const out = fs.createWriteStream(dest);

          res.on('data', (c) => {
            received += c.length;
            if (total && options.onProgress) {
              const now = Date.now();
              // 节流 200ms
              if ((now - lastUIUpdate) >= 200 || received >= total) {
                lastUIUpdate = now;
                // 简单瞬时速度
                const elapsed = (now - startTime) / 1000;
                const speedMBps = elapsed > 0 ? (received / 1024 / 1024 / elapsed) : 0;
                options.onProgress(
                  Math.min(99, Math.round(received * 100 / total)),
                  speedMBps,
                  1, 1  // 单线程
                );
              }
            }
            out.write(c);
          });
          res.on('end', () => { out.end(() => { out.close(); if (options.onProgress) options.onProgress(100, 0, 1, 1); resolve(); }); });
          res.on('error', (err) => { out.end(); reject(err); });
        });
        req.on('error', reject);
        req.setTimeout(60000, () => req.destroy(new Error('timeout')));
      });
    }

    // ---------- 分块下载单个 part ----------
    // progressCb(deltaBytes, phase): 实时回调，deltaBytes 是本次 data 事件增量
    // phase: 'start' | 'data' | 'done' | 'fail'
    function downloadChunk(url, rangeStart, rangeEnd, partFile, options, progressCb, retries = 3) {
      return new Promise((resolve, reject) => {
        const https = require('https');
        const http = require('http');
        const { URL } = require('url');
        const fs = require('fs');
        const u = new URL(url);
        const client = u.protocol === 'https:' ? https : http;

        // 断点续传：如果 part 文件已存在，读取其大小
        let existingSize = 0;
        try {
          if (fs.existsSync(partFile)) {
            existingSize = fs.statSync(partFile).size;
          }
        } catch {}

        // 计算本次 Range（续传则从 existingSize 开始）
        const actualStart = rangeStart + existingSize;
        if (actualStart > rangeEnd) {
          // 这个 part 已经下完了
          if (progressCb) progressCb(0, 'done');
          resolve(rangeEnd - rangeStart + 1);
          return;
        }

        const rangeHeader = existingSize > 0
          ? `bytes=${actualStart}-${rangeEnd}`
          : `bytes=${rangeStart}-${rangeEnd}`;
        const headers = baseHeaders(options, { 'Range': rangeHeader });

        if (progressCb) progressCb(0, 'start');

        const req = client.get({ hostname: u.hostname, path: u.pathname + u.search, headers }, (res) => {
          // 跟随重定向
          if (res.statusCode >= 300 && res.statusCode < 400 && res.headers.location) {
            downloadChunk(new URL(res.headers.location, url).href, rangeStart, rangeEnd, partFile, options, progressCb, retries).then(resolve).catch(reject);
            return;
          }

          if (res.statusCode !== 206) {
            // 不支持续传，重新从头下
            if (existingSize > 0 && retries > 0) {
              try { fs.unlinkSync(partFile); } catch {}
              downloadChunk(url, rangeStart, rangeEnd, partFile, options, progressCb, retries - 1).then(resolve).catch(reject);
              return;
            }
            if (progressCb) progressCb(0, 'fail');
            reject(`分块下载失败 HTTP ${res.statusCode}`);
            return;
          }

          // 追加写入（续传）或覆盖写入
          const flags = existingSize > 0 ? 'a' : 'w';
          const out = fs.createWriteStream(partFile, { flags });

          // 不用 pipe —— 手动转发 data 事件以便精确计数
          res.on('data', (chunk) => {
            out.write(chunk);
            if (progressCb) progressCb(chunk.length, 'data');
          });
          res.on('end', () => {
            out.end(() => {
              out.close();
              if (progressCb) progressCb(0, 'done');
              resolve(rangeEnd - rangeStart + 1);
            });
          });
          res.on('error', (err) => {
            out.end();
            out.close();
            if (progressCb) progressCb(0, 'fail');
            reject(err);
          });
        });

        req.on('error', (err) => {
          if (retries > 0) {
            // 网络错误，重试
            if (progressCb) progressCb(0, 'fail');
            downloadChunk(url, rangeStart, rangeEnd, partFile, options, progressCb, retries - 1).then(resolve).catch(reject);
          } else {
            if (progressCb) progressCb(0, 'fail');
            reject(err);
          }
        });
        req.setTimeout(120000, () => req.destroy(new Error('chunk timeout')));
      });
    }

    // ---------- 多线程分块下载（主入口） ----------
    async function downloadHttp(url, dest, options = {}) {
      const fs = require('fs');
      const threadCount = Math.max(1, Math.min(64, options.threadCount || 8));

      // 1. 先探测是否支持 Range
      const probe = await probeRange(url, options);

      if (!probe.rangeSupported || probe.totalSize === 0) {
        if (options.onLog) options.onLog(`  ↳ 服务端不支持多线程分块，回退单线程下载`);
        return downloadHttpSingle(url, dest, options);
      }

      const totalSize = probe.totalSize;
      if (totalSize < 2 * 1024 * 1024) {
        return downloadHttpSingle(url, dest, options);
      }

      const minChunk = 1024 * 1024;
      const actualThreads = Math.min(threadCount, Math.max(1, Math.floor(totalSize / minChunk)));
      if (options.onLog) options.onLog(`  ↳ 多线程分块下载: ${actualThreads} 线程 × ${(totalSize / 1024 / 1024).toFixed(1)}MB`);

      // 2. 计算每个 chunk 的范围
      const chunks = [];
      const chunkSize = Math.ceil(totalSize / actualThreads);
      for (let i = 0; i < actualThreads; i++) {
        const start = i * chunkSize;
        const end = Math.min(start + chunkSize - 1, totalSize - 1);
        chunks.push({ start, end, index: i });
      }

      // 3. 创建临时目录
      const destDir = path.dirname(dest);
      const destBase = path.basename(dest);
      const tempDir = path.join(destDir, `.part_${destBase}_${Date.now()}`);
      fs.mkdirSync(tempDir, { recursive: true });

      // ---------- 全局统计状态 ----------
      // 每个 chunk 的独立计数：{ index -> { bytes, phase } }
      const chunkStats = new Map();
      chunks.forEach(c => chunkStats.set(c.index, { bytes: 0, phase: 'idle' }));

      // 滑动窗口：保存 [timestamp, totalBytes] 采样点，计算瞬时速度
      const speedWindow = [];
      const WINDOW_MS = 1500; // 1.5 秒窗口
      const startTime = Date.now();

      // UI 节流
      let lastUIUpdate = 0;
      const UI_THROTTLE_MS = 200;

      function computeAndPushUI(force = false) {
        const now = Date.now();
        if (!force && (now - lastUIUpdate) < UI_THROTTLE_MS) return;
        lastUIUpdate = now;

        // 汇总：总字节 + 活跃线程数
        let totalBytes = 0;
        let activeThreads = 0;
        for (const s of chunkStats.values()) {
          totalBytes += s.bytes;
          if (s.phase === 'start' || s.phase === 'data') activeThreads++;
        }

        // 滑动窗口计算速度
        speedWindow.push([now, totalBytes]);
        // 清理过旧的采样点
        while (speedWindow.length > 1 && (now - speedWindow[0][0]) > WINDOW_MS) {
          speedWindow.shift();
        }
        let speedMBps = 0;
        if (speedWindow.length >= 2) {
          const [t0, b0] = speedWindow[0];
          const [t1, b1] = speedWindow[speedWindow.length - 1];
          const dt = (t1 - t0) / 1000;
          const db = b1 - b0;
          if (dt > 0) speedMBps = (db / 1024 / 1024) / dt;
        }

        // 真实字节百分比（下载过程 0-99%，合并完到 100%）
        const downloadPct = Math.min(99, Math.round(totalBytes * 100 / totalSize));

        if (options.onProgress) {
          options.onProgress(downloadPct, speedMBps, activeThreads, actualThreads);
        }
      }

      // 4. 并发下载所有 chunks
      try {
        const chunkPromises = chunks.map(({ start, end, index }) => {
          const partFile = path.join(tempDir, `part_${String(index).padStart(4, '0')}`);
          const expectedSize = end - start + 1;

          // 初始化（断点续传：已有的 part 也算）
          let initBytes = 0;
          try { if (fs.existsSync(partFile)) initBytes = fs.statSync(partFile).size; } catch {}
          const stat = chunkStats.get(index);
          stat.bytes = initBytes;
          if (initBytes >= expectedSize) stat.phase = 'done';

          // 给这个 chunk 一个实时回调
          const perChunkCb = (delta, phase) => {
            const s = chunkStats.get(index);
            s.phase = phase;
            if (delta > 0) s.bytes += delta;
            computeAndPushUI();
          };

          return downloadChunk(probe.finalUrl, start, end, partFile, options, perChunkCb).then(() => {
            // 精确校准：用文件实际大小（防丢包）
            let actual = expectedSize;
            try { actual = fs.statSync(partFile).size; } catch {}
            chunkStats.get(index).bytes = actual;
            chunkStats.get(index).phase = 'done';
            computeAndPushUI();
            return { index, partFile, expectedSize };
          });
        });

        const results = await Promise.all(chunkPromises);

        // 强制最终 UI 刷新（所有 chunk 都 done）
        computeAndPushUI(true);

        // 5. 进入合并阶段（95% → 99%）
        if (options.onLog) options.onLog(`  ↳ 合并 ${actualThreads} 个分块...`);
        if (options.onProgress) options.onProgress(97, 0, 0, actualThreads);

        const out = fs.createWriteStream(dest);
        for (const r of results.sort((a, b) => a.index - b.index)) {
          const chunkBuf = fs.readFileSync(r.partFile);
          out.write(chunkBuf);
        }
        await new Promise((resolve, reject) => {
          out.end(() => resolve());
          out.on('error', reject);
        });

        // 6. 清理临时文件
        try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}

        // 7. 完成 100%
        if (options.onProgress) options.onProgress(100, 0, 0, actualThreads);

        const totalMB = (totalSize / 1024 / 1024).toFixed(1);
        const elapsed = ((Date.now() - startTime) / 1000).toFixed(1);
        if (options.onLog) options.onLog(`  ↳ ✅ 完成: ${totalMB}MB / ${elapsed}s`);

      } catch (err) {
        try { fs.rmSync(tempDir, { recursive: true, force: true }); } catch {}
        throw err;
      }
    }

    ipcMain.once('download:stop', () => { stopped = true; if (activeProcess) activeProcess.kill('SIGKILL'); });
    processOne();
  });
});
ipcMain.on('download:stop', () => { if (activeProcess) activeProcess.kill('SIGKILL'); });
