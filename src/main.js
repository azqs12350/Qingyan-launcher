'use strict';

const { app, BrowserWindow, Tray, Menu, ipcMain, dialog, shell, nativeImage } = require('electron');
const path = require('node:path');
const fs = require('node:fs');
const crypto = require('node:crypto');
const { spawn } = require('node:child_process');

const APP_NAME = '清砚';
const APP_ID = 'com.qingyan.launcher';
const THEMES = ['midnight', 'graphite', 'ocean', 'lavender', 'sakura', 'dawn', 'forest', 'neon'];
const ICON_IDS = ['icon-01', 'icon-02', 'icon-03', 'icon-04', 'icon-05', 'icon-06', 'icon-07'];
const DEFAULT_ICON = 'icon-01';
const SEED_VERSION = 2;

// 源码库：每个软件一个 ASCII 目录名，避免中文路径在命令行/打包链路上出问题
const SOURCE_DIR_NAME = 'apps';
const STARPAGE_SOURCE_DIR = 'starpage';
const CLEANER_SOURCE_DIR = 'Cleaner';
const CLICKER_SOURCE_DIR = 'Clicker';
const DEDUPE_SOURCE_DIR = 'Dedupe';
const MEMCLEAN_SOURCE_DIR = 'MemClean';
const OPTIMIZE_SOURCE_DIR = 'Optimize';
const MONITOR_SOURCE_DIR = 'Monitor';
const VIDEO_SOURCE_DIR = 'video';
// Python 工具共用的运行时（完整 CPython 3.11 + 共享 site-packages）
const PYTHON_RUNTIME_DIR = 'runtime';
// 第三方外接软件统一放在项目根目录的 extern 下（支持子目录）
const EXTERN_SOURCE_DIR = 'extern';

const RUNNABLE_EXTS = new Set(['exe', 'lnk', 'bat', 'cmd', 'appref-ms', 'url']);

let mainWindow = null;
let tray = null;
let isQuitting = false;
const iconCache = new Map();

app.setName(APP_NAME);
app.setAppUserModelId(APP_ID);

if (!app.requestSingleInstanceLock()) {
  app.exit(0);
}

/* ------------------------------------------------------------ 目录与读写 */

// 项目根：asar 内资源用 app.getAppPath()（始终指向 app.asar 或源码目录）
const asarRoot = () => app.getAppPath();
// 被 asarUnpack 解包出的目录：打包后在 app.asar.unpacked/ 下，源码态与 asarRoot 相同
const unpackedRoot = () => (app.isPackaged ? app.getAppPath() + '.unpacked' : app.getAppPath());
// asar 外资源（extraResources）：打包后在 exe/resources/ 下
const externalRoot = () => (app.isPackaged ? path.dirname(app.getAppPath()) : app.getAppPath());

const rootDir = () => app.getPath('userData');
const appsDir = () => path.join(rootDir(), 'apps');
const settingsFile = () => path.join(rootDir(), 'settings.json');
// 源码库 / 清匣：Electron 能直接读 asar 里的 JS，继续用 asarRoot
const sourcesDir = () => path.join(asarRoot(), SOURCE_DIR_NAME);
const starpageSourceDir = () => path.join(sourcesDir(), STARPAGE_SOURCE_DIR);
const cleanerSourceDir = () => path.join(asarRoot(), CLEANER_SOURCE_DIR);
// Python / PowerShell / 第三方 Electron 工具：源码被解包到 asar.unpacked，否则外部进程读不到
const clickerSourceDir = () => path.join(unpackedRoot(), CLICKER_SOURCE_DIR);
const dedupeSourceDir = () => path.join(unpackedRoot(), DEDUPE_SOURCE_DIR);
const memcleanSourceDir = () => path.join(unpackedRoot(), MEMCLEAN_SOURCE_DIR);
const optimizeSourceDir = () => path.join(unpackedRoot(), OPTIMIZE_SOURCE_DIR);
const monitorSourceDir = () => path.join(unpackedRoot(), MONITOR_SOURCE_DIR);
const videoSourceDir = () => path.join(unpackedRoot(), VIDEO_SOURCE_DIR);
// Python 运行时和 extern 在打包后作为 extraResources 放在 resources/ 目录
const pythonRuntimeDir = () => path.join(externalRoot(), PYTHON_RUNTIME_DIR);
const externDir = () => path.join(externalRoot(), EXTERN_SOURCE_DIR);
// Playwright 浏览器内核也随 runtime 一起打包，避免换电脑时自动下载
const playwrightBrowsersDir = () => path.join(pythonRuntimeDir(), 'ms-playwright');

// 启动器主进程提前注入环境变量，后续 spawn 的所有子进程（Python / PowerShell / Electron）都会继承
if (fs.existsSync(playwrightBrowsersDir())) {
  process.env.PLAYWRIGHT_BROWSERS_PATH = playwrightBrowsersDir();
}

function readJson(file) {
  try {
    return JSON.parse(fs.readFileSync(file, 'utf8'));
  } catch {
    return null;
  }
}

function writeJson(file, data) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  const temp = `${file}.tmp`;
  fs.writeFileSync(temp, JSON.stringify(data, null, 2), 'utf8');
  fs.renameSync(temp, file);
}

function readSettings() {
  const raw = readJson(settingsFile()) || {};
  return {
    theme: THEMES.includes(raw.theme) ? raw.theme : 'midnight',
    icon: ICON_IDS.includes(raw.icon) ? raw.icon : DEFAULT_ICON,
    seedVersion: Number(raw.seedVersion) || 0
  };
}

function saveSettings(patch) {
  const next = { ...readSettings(), ...patch };
  writeJson(settingsFile(), next);
  return next;
}

/* ------------------------------------------------------------------ 条目 */

const appDir = (id) => path.join(appsDir(), id);
const metaFile = (id) => path.join(appDir(id), 'meta.json');
const iconFile = (id) => path.join(appDir(id), 'icon.png');

function loadApps() {
  let entries = [];
  try {
    entries = fs.readdirSync(appsDir(), { withFileTypes: true }).filter((entry) => entry.isDirectory());
  } catch {
    return [];
  }

  return entries
    .map((entry) => {
      // 每个软件一个独立子目录：<userData>/apps/<id>/meta.json + icon.png
      const meta = readJson(path.join(appsDir(), entry.name, 'meta.json'));
      if (!meta) return null;
      // relative 条目跟随启动器所在目录解析，换盘符、换目录后仍然有效
      const relative = typeof meta.relative === 'string' ? meta.relative : '';
      const target = relative ? path.join(asarRoot(), relative) : meta.path;
      if (typeof target !== 'string' || !target) return null;
      return {
        id: entry.name,
        name: meta.name || path.parse(target).name,
        path: target,
        relative,
        launchType: meta.launchType || path.extname(target).slice(1).toLowerCase() || 'exe',
        args: meta.args || '',
        note: meta.note || '',
        favorite: Boolean(meta.favorite),
        addedAt: meta.addedAt || '',
        lastLaunchedAt: meta.lastLaunchedAt || null,
        // 手动排序：有 order 就用 order，历史条目没写过 order，用 addedAt 时间戳参与比较
        order: Number.isFinite(meta.order) ? meta.order : Date.parse(meta.addedAt) || 0
      };
    })
    .filter(Boolean)
    .sort((a, b) => {
      const delta = a.order - b.order;
      if (delta !== 0) return delta;
      return String(a.addedAt).localeCompare(String(b.addedAt)) || a.id.localeCompare(b.id);
    });
}

// 新条目默认排到末尾：已有 order 取最大值 +1；历史条目按 addedAt 参与计算
function nextOrder() {
  return loadApps().reduce((max, item) => Math.max(max, item.order), 0) + 1;
}

function saveApp(record) {
  fs.mkdirSync(appDir(record.id), { recursive: true });
  writeJson(metaFile(record.id), {
    name: record.name,
    path: record.path,
    relative: record.relative || '',
    launchType: record.launchType,
    args: record.args || '',
    note: record.note || '',
    favorite: Boolean(record.favorite),
    addedAt: record.addedAt || new Date().toISOString(),
    lastLaunchedAt: record.lastLaunchedAt || null,
    order: Number.isFinite(record.order) ? record.order : nextOrder()
  });
}

function patchApp(id, patch) {
  const meta = readJson(metaFile(id));
  if (!meta) return false;
  writeJson(metaFile(id), { ...meta, ...patch });
  return true;
}

function removeApp(id) {
  const target = appDir(id);
  // 只删除启动器自己维护的目录，避免误删外部文件
  if (!path.resolve(target).startsWith(path.resolve(appsDir()))) return;
  fs.rmSync(target, { recursive: true, force: true });
  iconCache.delete(id);
}

async function cacheIcon(id, target) {
  const outPath = iconFile(id);
  // 主路径：Electron app.getFileIcon，最快最干净
  try {
    const image = await app.getFileIcon(target, { size: 'large' });
    if (!image.isEmpty()) {
      const buf = image.toPNG();
      // Electron 对只含 32×32 帧的 exe 返回极小 PNG（<1KB），放大到 tile-icon 的 60px 会模糊
      // 小于阈值时走 PowerShell 高质量放大到 128×128
      if (buf.length >= 1024) {
        fs.writeFileSync(outPath, buf);
        return;
      }
      // 小图标 → 继续走 fallback 放大
    }
  } catch {
    /* 继续走 fallback */
  }

  // Fallback：PowerShell System.Drawing.Icon + HighQualityBicubic 放大到 128×128
  try {
    const ps1 = path.join(externalRoot(), 'tools', 'extract-icon.ps1');
    if (!fs.existsSync(ps1)) return;
    await new Promise((resolve) => {
      const child = spawn(
        'powershell.exe',
        ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ps1],
        {
          env: { ...process.env, EXE_PATH: target, OUT_PATH: outPath },
          windowsHide: true,
          stdio: 'ignore'
        }
      );
      child.on('exit', () => resolve());
      child.on('error', () => resolve());
    });
  } catch {
    /* 最终失败，界面回退到首字母 */
  }
}

// 源码目录优先用它自己的 build/icon.png，拿不到再退回系统文件夹图标
async function cacheIconForSource(id, dir) {
  const candidates = [
    path.join(dir, 'build', 'icon.png'),
    path.join(dir, 'assets', 'icon.png'),
    path.join(dir, 'icon.png')
  ];
  const found = candidates.find((file) => fs.existsSync(file));
  if (found) {
    try {
      fs.copyFileSync(found, iconFile(id));
      return;
    } catch {
      /* 落到系统图标 */
    }
  }
  await cacheIcon(id, dir);
}

function iconDataUrl(id) {
  if (iconCache.has(id)) return iconCache.get(id);
  let dataUrl = null;
  try {
    const buffer = fs.readFileSync(iconFile(id));
    dataUrl = `data:image/png;base64,${buffer.toString('base64')}`;
  } catch {
    dataUrl = null;
  }
  iconCache.set(id, dataUrl);
  return dataUrl;
}

function resolveApps() {
  return loadApps().map((item) => ({
    ...item,
    missing: !fs.existsSync(item.path),
    icon: iconDataUrl(item.id)
  }));
}

async function addPrograms(filePaths) {
  const known = new Set(loadApps().map((item) => path.resolve(item.path).toLowerCase()));
  let added = 0;

  for (const raw of filePaths) {
    if (typeof raw !== 'string' || !raw) continue;
    const target = path.resolve(raw);
    if (!fs.existsSync(target)) continue;
    if (known.has(target.toLowerCase())) continue;

    let stat = null;
    try {
      stat = fs.statSync(target);
    } catch {
      continue;
    }

    // 目录 → 源码条目：必须有 package.json，启动时用本地 Electron 加载该目录
    if (stat.isDirectory()) {
      const pkgFile = path.join(target, 'package.json');
      if (!fs.existsSync(pkgFile)) continue;
      const pkg = readJson(pkgFile) || {};
      const id = crypto.randomUUID().slice(0, 8);
      saveApp({
        id,
        name: pkg.productName || pkg.name || path.basename(target),
        path: target,
        launchType: 'source',
        args: '',
        favorite: false,
        addedAt: new Date().toISOString(),
        lastLaunchedAt: null
      });
      await cacheIconForSource(id, target);
      known.add(target.toLowerCase());
      added += 1;
      continue;
    }

    const ext = path.extname(target).slice(1).toLowerCase();
    if (!RUNNABLE_EXTS.has(ext)) continue;

    const id = crypto.randomUUID().slice(0, 8);
    const record = {
      id,
      name: path.parse(target).name,
      path: target,
      launchType: ext,
      args: '',
      favorite: false,
      addedAt: new Date().toISOString(),
      lastLaunchedAt: null
    };
    saveApp(record);
    await cacheIcon(id, target);
    known.add(target.toLowerCase());
    added += 1;
  }

  return added;
}

/* -------------------------------------------------------------- 首次种子 */

// 老版本记录的是 dist 里的 exe / bat，统一改成源码目录启动
function isLegacyStarPage(item) {
  const target = item.path.toLowerCase();
  if (!target.includes('starpage') && !target.includes('星页')) return false;
  return target.endsWith('星页.exe') || target.endsWith('starpage-1.0.0-portable.exe') || target.endsWith('启动.bat');
}

async function seedApps() {
  const settings = readSettings();
  const sourceDir = starpageSourceDir();
  // 源码目录还没复制进来时保持原状，避免把条目改成指向不存在的路径
  const hasSource = fs.existsSync(sourceDir);

  if (hasSource) {
    for (const item of loadApps()) {
      if (item.launchType === 'source') continue;
      if (!isLegacyStarPage(item)) continue;
      patchApp(item.id, {
        name: '星页',
        path: sourceDir,
        launchType: 'source',
        note: item.note || '星页 · 本地笔记'
      });
      iconCache.delete(item.id);
      await cacheIconForSource(item.id, sourceDir);
    }
  }

  if (settings.seedVersion < SEED_VERSION && hasSource && loadApps().length === 0) {
    const id = crypto.randomUUID().slice(0, 8);
    saveApp({
      id,
      name: '星页',
      path: sourceDir,
      launchType: 'source',
      args: '',
      note: '星页 · 本地笔记',
      favorite: true,
      addedAt: new Date().toISOString(),
      lastLaunchedAt: null
    });
    await cacheIconForSource(id, sourceDir);
  }

  await ensureCleanerApp();
  await ensurePythonApps();
  await ensureMonitorApp();
  await ensureVideoApp();
  await ensureExternApps();

  if (settings.seedVersion !== SEED_VERSION && hasSource) saveSettings({ seedVersion: SEED_VERSION });
}

// 把同级的清匣源码目录登记为「源码」条目，复用启动器已有的注册与启动链路
async function ensureCleanerApp() {
  const dir = cleanerSourceDir();
  if (!fs.existsSync(path.join(dir, 'package.json'))) return;
  const target = path.resolve(dir).toLowerCase();
  if (loadApps().some((item) => path.resolve(item.path).toLowerCase() === target)) return;

  const id = crypto.randomUUID().slice(0, 8);
  saveApp({
    id,
    name: '清匣',
    path: dir,
    launchType: 'source',
    args: '',
    note: '清匣 · 空间清理',
    favorite: false,
    addedAt: new Date().toISOString(),
    lastLaunchedAt: null
  });
  await cacheIconForSource(id, dir);
}

// 把内置 Python 工具登记成「python」条目：path 是工具目录，args 是入口脚本
async function ensurePythonApps() {
  const tools = [
    { dir: clickerSourceDir(), name: '连点器', entry: 'main.py', note: '连点器 · 鼠标自动点击' },
    { dir: dedupeSourceDir(), name: '重复检测', entry: 'main.py', note: '重复检测 · 图片/视频去重' },
    { dir: memcleanSourceDir(), name: '内存清理', entry: 'main.py', note: '内存清理 · 一键释放运行内存' },
    { dir: optimizeSourceDir(), name: '系统优化', entry: 'main.py', note: '系统优化 · 重装脚本合集' }
  ];

  for (const tool of tools) {
    if (!fs.existsSync(path.join(tool.dir, tool.entry))) continue;
    const target = path.resolve(tool.dir).toLowerCase();
    if (loadApps().some((item) => path.resolve(item.path).toLowerCase() === target)) continue;

    const id = crypto.randomUUID().slice(0, 8);
    saveApp({
      id,
      name: tool.name,
      path: tool.dir,
      launchType: 'python',
      args: tool.entry,
      note: tool.note,
      favorite: false,
      addedAt: new Date().toISOString(),
      lastLaunchedAt: null
    });
    await cacheIconForSource(id, tool.dir);
  }
}

// 监控器是纯 PowerShell 工具：登记成「powershell」条目，path 按项目内相对目录解析
async function ensureMonitorApp() {
  const dir = monitorSourceDir();
  const entry = 'Monitor.ps1';
  if (!fs.existsSync(path.join(dir, entry))) return;
  if (loadApps().some((item) => item.relative === MONITOR_SOURCE_DIR)) return;

  const id = crypto.randomUUID().slice(0, 8);
  saveApp({
    id,
    name: '监控器',
    path: dir,
    relative: MONITOR_SOURCE_DIR,
    launchType: 'powershell',
    args: entry,
    note: '监控器 · 桌面性能悬浮窗',
    favorite: false,
    addedAt: new Date().toISOString(),
    lastLaunchedAt: null
  });
  await cacheIconForSource(id, dir);
}

// 视频下载器是 Electron 源码项目：登记成「source」条目，复用启动器内置的 Electron 运行时
async function ensureVideoApp() {
  const dir = videoSourceDir();
  if (!fs.existsSync(path.join(dir, 'package.json'))) return;
  const target = path.resolve(dir).toLowerCase();
  if (loadApps().some((item) => path.resolve(item.path).toLowerCase() === target)) return;

  const id = crypto.randomUUID().slice(0, 8);
  saveApp({
    id,
    name: '视频下载器',
    path: dir,
    launchType: 'source',
    args: '',
    note: '视频下载器 · B站/抖音视频下载',
    favorite: false,
    addedAt: new Date().toISOString(),
    lastLaunchedAt: null
  });
  await cacheIconForSource(id, dir);
}

// 第三方 exe 的英文→中文名称映射：按路径片段正则匹配，命中则用中文名，否则回退到文件名
const EXTERN_NAME_MAP = [
  { pattern: /ClearTools/i, name: 'ClearTools 清理工具', note: '外部 · 清理工具' },
  { pattern: /cpuz/i, name: 'CPU-Z', note: '外部 · CPU 信息检测' },
  { pattern: /optimizerDuck/i, name: 'Optimizer Duck', note: '外部 · 系统优化鸭' },
  { pattern: /GeZi-download/i, name: 'GeZi 下载器', note: '外部 · 下载工具' },
  { pattern: /Motrix/i, name: 'Motrix 下载器', note: '外部 · 多协议下载器' },
  { pattern: /QuickMemoryTestOK/i, name: 'QuickMemoryTestOK 内存测试', note: '外部 · 内存稳定性测试' }
];

function resolveExternName(filePath) {
  for (const rule of EXTERN_NAME_MAP) {
    if (rule.pattern.test(filePath)) return { name: rule.name, note: rule.note };
  }
  // 没有命中映射 → 去掉扩展名和版本号尾巴，保留可读的原始名
  const base = path.parse(filePath).name;
  const cleaned = base.replace(/[-_.\s]+v?\d[\d.]*(?:[-_.\s]+(?:x64|x86|p|portable))*$/i, '').trim();
  return { name: cleaned || base, note: '外部程序' };
}

// 递归扫描 extern 目录下所有 .exe（含子目录），跳过 resources/locales 等内部依赖目录
function scanExternExes(dir) {
  const results = [];
  if (!fs.existsSync(dir)) return results;

  // 这些目录是程序的内部依赖，不是用户直接运行的主程序
  const SKIP_DIR_NAMES = new Set([
    'resources', 'locales', 'bin', 'internal', 'tools',
    'node_modules', 'dist', 'build', 'lib', 'libs'
  ]);

  const walk = (current) => {
    let entries;
    try {
      entries = fs.readdirSync(current, { withFileTypes: true });
    } catch {
      return;
    }
    for (const entry of entries) {
      const full = path.join(current, entry.name);
      if (entry.isDirectory()) {
        if (SKIP_DIR_NAMES.has(entry.name.toLowerCase())) continue;
        walk(full);
      } else if (entry.isFile() && entry.name.toLowerCase().endsWith('.exe')) {
        results.push(full);
      }
    }
  };
  walk(dir);
  return results;
}

// 幂等注册 extern 目录下的所有 .exe：已存在的跳过，新增的登记并提取原生图标
async function ensureExternApps() {
  const dir = externDir();
  if (!fs.existsSync(dir)) return;

  const exes = scanExternExes(dir);
  if (exes.length === 0) return;

  // 已有路径集合（转小写比较），避免重复注册
  const existing = new Set(loadApps().map((item) => path.resolve(item.path).toLowerCase()));

  for (const exePath of exes) {
    const resolved = path.resolve(exePath);
    if (existing.has(resolved.toLowerCase())) continue;

    const { name, note } = resolveExternName(exePath);
    const id = crypto.randomUUID().slice(0, 8);
    saveApp({
      id,
      name,
      path: exePath,
      launchType: 'exe',
      args: '',
      note,
      favorite: false,
      addedAt: new Date().toISOString(),
      lastLaunchedAt: null
    });
    await cacheIcon(id, exePath);
    existing.add(resolved.toLowerCase());
  }
}

/* --------------------------------------------------------------- 应用图标 */

// 内置图标统一放在 assets/icons 下（随 assets/**/* 一起发布）
function iconPathFor(id) {
  const safe = ICON_IDS.includes(id) ? id : DEFAULT_ICON;
  return path.join(asarRoot(), 'assets', 'icons', `${safe}.png`);
}

function iconImageFor(id) {
  const image = nativeImage.createFromPath(iconPathFor(id));
  return image.isEmpty() ? null : image;
}

function trayImageFor(id) {
  // 托盘图标用 .ico 最佳：内嵌多尺寸 (16/24/32/48/256)，Windows 原生精确匹配
  // PNG 单尺寸让 Electron 缩放，效果不如 .ico 直接给系统选
  const safe = ICON_IDS.includes(id) ? id : DEFAULT_ICON;
  const icoPath = path.join(asarRoot(), 'build', 'icon.ico');
  if (fs.existsSync(icoPath)) {
    const ico = nativeImage.createFromPath(icoPath);
    if (!ico.isEmpty()) return ico;
  }
  return iconImageFor(safe);
}

function applyAppIcon(id) {
  if (mainWindow && !mainWindow.isDestroyed()) {
    mainWindow.setIcon(windowIcon());
  }
  if (tray) {
    const image = trayImageFor(id);
    if (image) tray.setImage(image);
  }
}

let iconThumbs = null;
function iconChoices() {
  if (iconThumbs) return iconThumbs;
  iconThumbs = ICON_IDS.map((id) => {
    const image = iconImageFor(id);
    return {
      id,
      thumb: image ? image.resize({ width: 128, height: 128, quality: 'best' }).toDataURL() : null
    };
  });
  return iconThumbs;
}

/* ------------------------------------------------------------------ 窗口 */

function windowIcon() {
  // 窗口/任务栏图标优先用 .ico（内嵌多尺寸），Windows 原生识别最佳
  const icoPath = path.join(__dirname, '..', 'build', 'icon.ico');
  if (fs.existsSync(icoPath)) {
    const ico = nativeImage.createFromPath(icoPath);
    if (!ico.isEmpty()) return ico;
  }
  // fallback: PNG
  const pngPath = path.join(__dirname, '..', 'assets', 'icon.png');
  return nativeImage.createFromPath(pngPath);
}

function createWindow() {
  mainWindow = new BrowserWindow({
    width: 1280,
    height: 812,
    minWidth: 1024,
    minHeight: 660,
    show: false,
    frame: false,
    title: APP_NAME,
    icon: windowIcon(),
    backgroundColor: '#00000000',
    backgroundMaterial: 'acrylic',
    roundedCorners: true,
    hasShadow: true,
    autoHideMenuBar: true,
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      spellcheck: false
    }
  });

  Menu.setApplicationMenu(null);
  mainWindow.removeMenu();
  mainWindow.loadFile(path.join(__dirname, 'renderer', 'index.html'));

  if (!app.isPackaged) {
    mainWindow.webContents.on('console-message', (_event, level, message, line, sourceId) => {
      console.log(`[renderer:${level}] ${message} (${sourceId}:${line})`);
    });
    mainWindow.webContents.on('preload-error', (_event, file, error) => {
      console.log(`[preload-error] ${file}: ${error}`);
    });
  }

  mainWindow.once('ready-to-show', () => {
    mainWindow.show();
    mainWindow.focus();
  });

  const pushState = () => {
    if (!mainWindow || mainWindow.isDestroyed()) return;
    mainWindow.webContents.send('window:state', {
      maximized: mainWindow.isMaximized(),
      focused: mainWindow.isFocused()
    });
  };

  for (const event of ['maximize', 'unmaximize', 'focus', 'blur', 'enter-full-screen', 'leave-full-screen']) {
    mainWindow.on(event, pushState);
  }

  // 关闭 = 收到托盘，不退出进程
  mainWindow.on('close', (event) => {
    if (isQuitting) return;
    event.preventDefault();
    mainWindow.hide();
  });

  mainWindow.on('closed', () => {
    mainWindow = null;
  });
}

function showWindow() {
  if (!mainWindow || mainWindow.isDestroyed()) {
    createWindow();
    return;
  }
  const wasMinimized = mainWindow.isMinimized();
  const wasHidden = !mainWindow.isVisible();

  if (wasMinimized) mainWindow.restore();
  mainWindow.show();
  mainWindow.focus();

  // 背景透明 + backgroundMaterial: 'acrylic' 的窗口在 hide() → show() 后
  // Windows DWM 不会立即恢复合成，导致窗口可见但内容不渲染（全透明）。
  // 通过一次 1 像素的 bounds 抖动强制触发 DWM 重新合成 acrylic 层。
  if (wasHidden && !wasMinimized) {
    const bounds = mainWindow.getBounds();
    setTimeout(() => {
      if (!mainWindow || mainWindow.isDestroyed()) return;
      mainWindow.setBounds({ ...bounds, x: bounds.x + 1 });
      setTimeout(() => {
        if (!mainWindow || mainWindow.isDestroyed()) return;
        mainWindow.setBounds(bounds);
      }, 30);
    }, 0);
  }
}

function quitApp() {
  isQuitting = true;
  app.quit();
}

function createTray() {
  const settings = readSettings();
  const image = trayImageFor(settings.icon);
  tray = new Tray(image || windowIcon());
  tray.setToolTip(`${APP_NAME} · 桌面启动器`);
  tray.setContextMenu(
    Menu.buildFromTemplate([
      { label: `显示${APP_NAME}`, click: showWindow },
      { label: '打开数据目录', click: () => shell.openPath(appsDir()) },
      { type: 'separator' },
      { label: `退出${APP_NAME}`, click: quitApp }
    ])
  );
  tray.on('click', showWindow);
  tray.on('double-click', showWindow);
}

app.on('second-instance', showWindow);

app.whenReady().then(async () => {
  await seedApps();
  createWindow();
  createTray();
  applyAppIcon(readSettings().icon);
});

app.on('before-quit', () => {
  isQuitting = true;
});

app.on('window-all-closed', () => {
  // 窗口只是隐藏到托盘，这里不退出；真正退出走托盘菜单
});

app.on('activate', showWindow);

/* ------------------------------------------------------------------ IPC */

ipcMain.handle('launcher:list', () => resolveApps());

ipcMain.handle('launcher:add', async () => {
  const result = await dialog.showOpenDialog(mainWindow, {
    title: '选择要添加的程序',
    buttonLabel: '添加到启动器',
    properties: ['openFile', 'multiSelections', 'dontAddToRecent'],
    filters: [
      { name: '程序', extensions: ['exe', 'lnk', 'bat', 'cmd', 'appref-ms', 'url'] },
      { name: '所有文件', extensions: ['*'] }
    ]
  });
  if (result.canceled) return { added: 0, apps: resolveApps() };
  const added = await addPrograms(result.filePaths);
  return { added, apps: resolveApps() };
});

ipcMain.handle('launcher:add-paths', async (_event, filePaths) => {
  const added = await addPrograms(Array.isArray(filePaths) ? filePaths : []);
  return { added, apps: resolveApps() };
});

ipcMain.handle('launcher:remove', (_event, id) => {
  removeApp(id);
  return resolveApps();
});

ipcMain.handle('launcher:remove-missing', () => {
  for (const item of loadApps()) {
    if (!fs.existsSync(item.path)) removeApp(item.id);
  }
  return resolveApps();
});

ipcMain.handle('launcher:favorite', (_event, id) => {
  const meta = readJson(metaFile(id));
  if (meta) patchApp(id, { favorite: !meta.favorite });
  return resolveApps();
});

// 保存手动排序：按传入顺序重写 order，未传入的条目按原有顺序追加到末尾
ipcMain.handle('launcher:reorder', (_event, ids) => {
  if (!Array.isArray(ids)) return resolveApps();

  const apps = loadApps();
  const known = new Map(apps.map((item) => [item.id, item]));
  const ordered = [];
  const seen = new Set();

  for (const id of ids) {
    if (typeof id !== 'string' || !known.has(id) || seen.has(id)) continue;
    seen.add(id);
    ordered.push(id);
  }
  for (const app of apps) {
    if (!seen.has(app.id)) ordered.push(app.id);
  }

  ordered.forEach((id, index) => patchApp(id, { order: index }));
  return resolveApps();
});

// 用启动器自带的 Electron 直接加载源码目录，不打包、不生成 dist
function electronBinary() {
  return path.join(asarRoot(), 'node_modules', 'electron', 'dist', 'electron.exe');
}

async function launchFromSource(dir) {
  if (!fs.existsSync(path.join(dir, 'package.json'))) {
    launchLog('source', `missing package.json: ${dir}`);
    return { ok: false, message: '源码目录缺少 package.json，无法按源码启动' };
  }
  const binary = electronBinary();
  if (!fs.existsSync(binary)) {
    launchLog('source', `missing electron binary: ${binary}`);
    return { ok: false, message: '未找到本地 Electron 运行时（node_modules 缺失）' };
  }

  // 视频下载器带 Python 脚本：按它自己的依赖判定运行时是否就绪，缺包时先初始化
  if (path.basename(dir).toLowerCase() === VIDEO_SOURCE_DIR) {
    if (!pythonRuntimeReady('video')) {
      launchLog('source', `video python deps missing: ${pythonMissingDeps('video').join(',') || 'none'}, running init-runtime.ps1`);
      const ensured = await initPythonRuntime();
      if (!ensured.ok) return ensured;
    }
  }

  // Electron 本身是 GUI 程序，detached 不会隐藏它的窗口；日志仍要落盘以便排查启动即退出
  const command = `"${binary}" "${dir}"`;
  const fd = openStdioLog('source', `command: ${command}\ncwd: ${dir}`);
  launchLog('source', `launch cmd=${command} cwd=${dir}`);
  try {
    const child = spawn(binary, [dir], {
      cwd: dir,
      detached: true,
      stdio: ['ignore', fd === null ? 'ignore' : fd, fd === null ? 'ignore' : fd]
    });
    launchLog('source', `spawn pid=${child.pid}`);
    child.on('error', (error) => launchLog('source', `spawn error: ${error?.stack || error}`));
    child.on('exit', (code, signal) => launchLog('source', `exit pid=${child.pid} code=${code} signal=${signal}`));
    child.unref();
  } catch (error) {
    launchLog('source', `spawn threw: ${error?.stack || error}`);
    return { ok: false, message: String(error?.message || error) };
  } finally {
    closeFd(fd);
  }
  return { ok: true };
}

// 各 Python 工具实际依赖的包（相对 runtime\python\Lib\site-packages 的路径）
const PYTHON_TOOL_DEPS = {
  Clicker: ['PyQt5', 'pynput'],
  Dedupe: ['customtkinter', 'cv2', 'faiss', 'PIL', 'numpy', 'scipy', 'skimage', 'imagehash', 'imageio', 'rich', 'tifffile', 'watchdog'],
  MemClean: ['PyQt5'],
  Optimize: ['customtkinter'],
  video: ['yt_dlp', 'playwright', 'win32/win32crypt.pyd', 'Cryptodome']
};

function pythonMissingDeps(tool) {
  const sitePackages = path.join(pythonRuntimeDir(), 'python', 'Lib', 'site-packages');
  const deps = PYTHON_TOOL_DEPS[tool] || [];
  return deps.filter((dep) => !fs.existsSync(path.join(sitePackages, dep)));
}

// 共享 Python 运行时是否已就绪：解释器 + 安装标记 + 指定工具（缺省为全部工具）的实际依赖
function pythonRuntimeReady(tool) {
  const dir = pythonRuntimeDir();
  if (!fs.existsSync(path.join(dir, 'python', 'python.exe'))) return false;
  if (!fs.existsSync(path.join(dir, 'ready.json'))) return false;
  const tools = tool ? [tool] : Object.keys(PYTHON_TOOL_DEPS);
  return tools.every((name) => pythonMissingDeps(name).length === 0);
}

// 调用 runtime\init-runtime.ps1 重建或修复环境（首次启动、换机后自动执行）
function initPythonRuntime() {
  return new Promise((resolve) => {
    const script = path.join(pythonRuntimeDir(), 'init-runtime.ps1');
    if (!fs.existsSync(script)) {
      resolve({ ok: false, message: '缺少 runtime\\init-runtime.ps1，无法初始化 Python 环境' });
      return;
    }

    let child;
    try {
      child = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', script], {
        cwd: pythonRuntimeDir(),
        windowsHide: true,
        stdio: 'ignore'
      });
    } catch (error) {
      resolve({ ok: false, message: String(error?.message || error) });
      return;
    }

    child.on('error', (error) => resolve({ ok: false, message: String(error?.message || error) }));
    child.on('exit', (code) => {
      if (code === 0 && pythonRuntimeReady()) resolve({ ok: true });
      else resolve({ ok: false, message: 'Python 运行环境初始化失败，请运行 runtime\\修复运行环境.cmd 查看详细信息' });
    });
  });
}

// 各启动链路的日志统一放在 userData/logs，不污染源码目录
function launchLog(name, message) {
  try {
    const file = path.join(rootDir(), 'logs', `${name}-launch.log`);
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.appendFileSync(file, `[${new Date().toISOString()}] ${message}\n`, 'utf8');
  } catch {
    // 日志写不进去也不能影响启动
  }
}

const pythonLog = (message) => launchLog('python', message);

// 子进程 stdout/stderr 落盘，避免启动异常被静默丢弃；返回文件句柄，失败返回 null
function openStdioLog(name, header) {
  try {
    const file = path.join(rootDir(), 'logs', `${name}-stdio.log`);
    fs.mkdirSync(path.dirname(file), { recursive: true });
    const fd = fs.openSync(file, 'a');
    fs.writeSync(fd, `\n===== ${new Date().toISOString()} =====\n${header}\n`);
    return fd;
  } catch {
    return null;
  }
}

function closeFd(fd) {
  if (fd === null) return;
  try {
    fs.closeSync(fd);
  } catch {
    /* 句柄已交给子进程 */
  }
}

// Python 工具：以工具目录为 cwd 启动入口脚本，解释器与依赖都来自项目内 runtime
async function launchFromPython(dir, entry) {
  const script = path.join(dir, entry || 'main.py');
  const tool = path.basename(dir);
  const missing = pythonMissingDeps(tool);
  pythonLog(`launch request dir=${dir} entry=${entry || 'main.py'} runtimeReady=${pythonRuntimeReady(tool)} missing=${missing.join(',') || 'none'}`);

  if (!pythonRuntimeReady(tool)) {
    pythonLog('runtime not ready, running init-runtime.ps1');
    const ensured = await initPythonRuntime();
    if (!ensured.ok) {
      pythonLog(`runtime init failed: ${ensured.message}`);
      return ensured;
    }
    pythonLog('runtime init ok');
  }

  const pythonDir = path.join(pythonRuntimeDir(), 'python');
  const pythonw = path.join(pythonDir, 'pythonw.exe');
  const python = path.join(pythonDir, 'python.exe');
  // 必须用 pythonw.exe 且不要 windowsHide：windowsHide 会把进程的首个窗口设为隐藏，
  // 导致 Qt/Tk 窗口实际已创建但永远不可见
  const exe = fs.existsSync(pythonw) ? pythonw : python;

  if (!fs.existsSync(exe)) {
    pythonLog(`missing interpreter: ${exe}`);
    return { ok: false, message: 'Python 运行时缺失，请运行 runtime\\修复运行环境.cmd' };
  }
  if (!fs.existsSync(script)) {
    pythonLog(`missing entry script: ${script}`);
    return { ok: false, message: `找不到入口脚本：${entry || 'main.py'}` };
  }

  // 子进程的 stdout/stderr 直接落到日志文件，异常不会再被丢弃
  const stdioFile = path.join(rootDir(), 'logs', `${path.basename(dir)}-stdio.log`);
  let fd = null;
  try {
    fs.mkdirSync(path.dirname(stdioFile), { recursive: true });
    fd = fs.openSync(stdioFile, 'a');
    fs.writeSync(fd, `\n===== ${new Date().toISOString()} =====\ncommand: "${exe}" "${script}"\ncwd: ${dir}\n`);
  } catch {
    fd = null;
  }

  try {
    const child = spawn(exe, [script], {
      cwd: dir,
      detached: true,
      stdio: ['ignore', fd === null ? 'ignore' : fd, fd === null ? 'ignore' : fd]
    });
    pythonLog(`spawn pid=${child.pid} exe=${exe} script=${script} cwd=${dir}`);
    child.on('error', (error) => pythonLog(`spawn error: ${error?.stack || error}`));
    child.on('exit', (code, signal) => pythonLog(`exit pid=${child.pid} code=${code} signal=${signal}`));
    child.unref();
  } catch (error) {
    pythonLog(`spawn threw: ${error?.stack || error}`);
    return { ok: false, message: String(error?.message || error) };
  } finally {
    if (fd !== null) {
      try {
        fs.closeSync(fd);
      } catch {
        /* 句柄已交给子进程 */
      }
    }
  }

  return { ok: true };
}

// PowerShell 工具（监控器）：以工具目录为 cwd 运行脚本，全部使用系统自带解释器
async function launchFromPowerShell(dir, entry) {
  const script = path.join(dir, entry || 'Monitor.ps1');
  if (!fs.existsSync(script)) {
    launchLog('powershell', `missing script: ${script}`);
    return { ok: false, message: `找不到 PowerShell 脚本：${entry || 'Monitor.ps1'}` };
  }

  const systemRoot = process.env.SystemRoot || 'C:\\Windows';
  const exe = path.join(systemRoot, 'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe');
  if (!fs.existsSync(exe)) {
    launchLog('powershell', `missing interpreter: ${exe}`);
    return { ok: false, message: '未找到 Windows PowerShell（powershell.exe）' };
  }

  // 交给系统 Shell 启动隐藏的 VBS 引导器，由 wscript 以普通用户进程拉起 PowerShell：
  // 1) 不用 detached：Node 在 Windows 上会以 DETACHED_PROCESS 启动，实测 PowerShell 直接退出、窗口不出现；
  // 2) 不直接非 detached 拉起：启动器退出时子进程会被 Chromium 的作业对象一起结束，悬浮窗跟着消失；
  // 3) VBS 以隐藏窗口运行 PowerShell，不弹控制台，WinForms 主窗口正常可见，且进程独立于启动器；
  // 4) 引导脚本只写启动/退出记录，不再把 PowerShell 输出重定向进同一个日志文件——否则悬浮窗运行期间
  //    该文件一直被占用，下次点击会在 OpenTextFile 处报 800A0046「没有权限」；
  // 5) 重复点击由 Monitor.ps1 的命名互斥量（Local\QingYan.Monitor.Overlay）兜底，不会叠加第二个悬浮窗。
  const vbs = path.join(dir, '启动Monitor.vbs');
  if (!fs.existsSync(vbs)) {
    launchLog('powershell', `missing bootstrap: ${vbs}`);
    return { ok: false, message: '缺少启动引导脚本：启动Monitor.vbs' };
  }

  const command = `wscript.exe "${vbs}"`;
  launchLog('powershell', `launch cmd=${command} cwd=${dir}`);

  try {
    // 让引导脚本把启动/退出记录写进启动器日志目录；写完立刻还原，避免影响其他应用的启动链路
    const previousLogDir = process.env.QINGYAN_LAUNCH_LOG_DIR;
    process.env.QINGYAN_LAUNCH_LOG_DIR = path.join(rootDir(), 'logs');
    let error;
    try {
      error = await shell.openPath(vbs);
    } finally {
      if (previousLogDir === undefined) {
        delete process.env.QINGYAN_LAUNCH_LOG_DIR;
      } else {
        process.env.QINGYAN_LAUNCH_LOG_DIR = previousLogDir;
      }
    }
    if (error) {
      launchLog('powershell', `shell open failed: ${error}`);
      return { ok: false, message: error };
    }
    launchLog('powershell', `shell open ok, script=${script}`);
  } catch (error) {
    launchLog('powershell', `shell open threw: ${error?.stack || error}`);
    return { ok: false, message: String(error?.message || error) };
  }
  return { ok: true };
}

// 内存清理：静默跑一次清理并读回结果，不创建任何窗口。
// 参数化入口放在工具自己的 main.py（--clean / --report），启动器不重复实现清理逻辑。
function runMemCleanSilent() {
  const dir = memcleanSourceDir();
  const entry = path.join(dir, 'main.py');
  if (!fs.existsSync(entry)) return Promise.resolve({ ok: false, message: '找不到内存清理入口脚本' });

  const pythonDir = path.join(pythonRuntimeDir(), 'python');
  const pythonw = path.join(pythonDir, 'pythonw.exe');
  const python = path.join(pythonDir, 'python.exe');
  const exe = fs.existsSync(pythonw) ? pythonw : python;
  if (!fs.existsSync(exe)) {
    return Promise.resolve({ ok: false, message: 'Python 运行时缺失，请运行 runtime\\修复运行环境.cmd' });
  }

  const report = path.join(rootDir(), 'logs', `memclean-report-${process.pid}.json`);
  try {
    fs.mkdirSync(path.dirname(report), { recursive: true });
    fs.rmSync(report, { force: true });
  } catch {
    /* 旧报告清不掉时按读取失败处理 */
  }

  launchLog('memclean', `silent clean start exe=${exe} entry=${entry}`);

  return new Promise((resolve) => {
    let settled = false;
    const finish = (payload) => {
      if (settled) return;
      settled = true;
      resolve(payload);
    };

    let child;
    try {
      child = spawn(exe, [entry, '--clean', '--report', report], {
        cwd: dir,
        windowsHide: true,
        stdio: 'ignore'
      });
    } catch (error) {
      finish({ ok: false, message: String(error?.message || error) });
      return;
    }

    const timer = setTimeout(() => {
      try {
        child.kill();
      } catch {
        /* 进程已退出 */
      }
    }, 120000);

    child.on('error', (error) => {
      clearTimeout(timer);
      launchLog('memclean', `spawn error: ${error?.stack || error}`);
      finish({ ok: false, message: String(error?.message || error) });
    });

    child.on('exit', (code) => {
      clearTimeout(timer);
      const payload = readJson(report);
      try {
        fs.rmSync(report, { force: true });
      } catch {
        /* 临时报告清理失败不影响结果 */
      }
      if (!payload || !payload.result) {
        launchLog('memclean', `silent clean failed code=${code} report=${report}`);
        finish({ ok: false, message: code === 0 ? '清理结果读取失败' : `清理进程退出码 ${code}` });
        return;
      }
      launchLog('memclean', `silent clean done code=${code} delta=${payload.result.delta}`);
      finish({ ok: true, result: payload.result });
    });
  });
}

ipcMain.handle('memclean:clean', () => runMemCleanSilent());

ipcMain.handle('launcher:launch', async (_event, id) => {
  const item = loadApps().find((entry) => entry.id === id);
  if (!item) return { ok: false, message: '找不到这个程序条目' };
  if (!fs.existsSync(item.path)) {
    return {
      ok: false,
      message:
        item.launchType === 'source'
          ? '源码目录不存在'
          : item.launchType === 'powershell'
            ? '工具目录不存在'
            : '源文件路径已失效'
    };
  }

  if (item.launchType === 'source') {
    const result = await launchFromSource(item.path);
    if (!result.ok) return result;
  } else if (item.launchType === 'python') {
    const result = await launchFromPython(item.path, item.args);
    if (!result.ok) return result;
  } else if (item.launchType === 'powershell') {
    const result = launchFromPowerShell(item.path, item.args);
    if (!result.ok) return result;
  } else if (item.launchType === 'url') {
    try {
      await shell.openExternal(item.path);
    } catch (error) {
      launchLog('app', `open url failed: ${item.path} ${error?.message || error}`);
      return { ok: false, message: String(error?.message || error) };
    }
  } else {
    // exe / lnk / bat / cmd 交给系统 ShellExecute：它不设置隐藏窗口，失败原因同时写日志并回传界面
    launchLog('app', `open path=${item.path} type=${item.launchType}`);
    const error = await shell.openPath(item.path);
    if (error) {
      launchLog('app', `open failed: ${item.path} ${error}`);
      return { ok: false, message: error };
    }
  }

  patchApp(id, { lastLaunchedAt: new Date().toISOString() });
  return { ok: true };
});

ipcMain.handle('launcher:reveal', (_event, id) => {
  const item = loadApps().find((entry) => entry.id === id);
  if (!item) return false;
  shell.showItemInFolder(item.path);
  return true;
});

ipcMain.handle('launcher:open-app-dir', (_event, id) => {
  shell.openPath(appDir(id));
  return true;
});

ipcMain.handle('launcher:clear', () => {
  for (const item of loadApps()) removeApp(item.id);
  return resolveApps();
});

ipcMain.handle('settings:get', () => readSettings());

ipcMain.handle('settings:theme', (_event, theme) => {
  if (!THEMES.includes(theme)) return readSettings();
  return saveSettings({ theme });
});

ipcMain.handle('settings:icon', (_event, id) => {
  if (!ICON_IDS.includes(id)) return readSettings();
  const settings = saveSettings({ icon: id });
  applyAppIcon(id);
  return settings;
});

ipcMain.handle('app:icons', () => iconChoices());

ipcMain.handle('app:info', () => ({
  name: APP_NAME,
  version: app.getVersion(),
  electron: process.versions.electron,
  platform: `${process.platform} ${process.arch}`,
  appsDir: appsDir(),
  settingsPath: settingsFile()
}));

ipcMain.handle('app:open-data-dir', () => {
  fs.mkdirSync(appsDir(), { recursive: true });
  shell.openPath(rootDir());
  return true;
});

ipcMain.on('window:minimize', () => mainWindow?.minimize());
ipcMain.on('window:toggle-maximize', () => {
  if (!mainWindow) return;
  if (mainWindow.isMaximized()) mainWindow.unmaximize();
  else mainWindow.maximize();
});
ipcMain.on('window:close', () => mainWindow?.close());
