'use strict';

const { app, BrowserWindow, Menu, ipcMain, shell } = require('electron');
const path = require('node:path');
const fs = require('node:fs');
const fsp = fs.promises;
const os = require('node:os');
const { execFile } = require('node:child_process');

const APP_NAME = '清匣';
const APP_ID = 'com.qingyan.cleaner';
const THEMES = ['midnight', 'graphite', 'ocean', 'lavender', 'sakura', 'dawn', 'forest', 'neon'];
const DEFAULT_THEME = 'midnight';

// 单次扫描的条目上限，避免极端目录把主进程拖住
const MAX_ENTRIES = 200000;
// 每个分类最多回传的失败明细条数
const FAILURE_LIMIT = 60;

let mainWindow = null;
let adminState = null;
let scanning = false;
let cleaning = false;
let targetScanning = false;
let targetTrashing = false;

app.setName(APP_NAME);
app.setAppUserModelId(APP_ID);

if (!app.requestSingleInstanceLock()) {
  app.exit(0);
}

/* ------------------------------------------------------------------ 路径 */

function envPaths() {
  const sysRoot = process.env.SystemRoot || 'C:\\Windows';
  const local = process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local');
  const roaming = process.env.APPDATA || path.join(os.homedir(), 'AppData', 'Roaming');
  const programData = process.env.ProgramData || 'C:\\ProgramData';
  const userTemp = app.getPath('temp');
  return { sysRoot, local, roaming, programData, userTemp };
}

// 个人文件目录永远不进入清理范围，作为白名单之外的最后一道保险
function protectedDirs() {
  const keys = ['documents', 'desktop', 'downloads', 'pictures', 'videos', 'music'];
  return keys
    .map((key) => {
      try {
        return path.resolve(app.getPath(key)).toLowerCase();
      } catch {
        return '';
      }
    })
    .filter(Boolean);
}

function isProtectedDir(dir) {
  if (!dir) return true;
  const target = path.resolve(dir).toLowerCase();
  // 个人目录本身及其内部路径一律不参与清理
  return protectedDirs().some(
    (item) => target === item || target.startsWith(`${item}${path.sep}`)
  );
}

function isInside(child, root) {
  const rel = path.relative(path.resolve(root), path.resolve(child));
  return rel !== '' && !rel.startsWith('..') && !path.isAbsolute(rel);
}

/* -------------------------------------------------------------- 分类定义 */

// 浏览器只清可重建的纯缓存；扩展、登录态与站点存储一律不进入清理范围
const CHROMIUM_CACHE_DIRS = [
  'Cache',
  'Code Cache',
  'GPUCache',
  'ShaderCache',
  'GrShaderCache',
  'DawnCache'
];

const BROWSER_CACHE_BASENAMES = new Set([
  'cache',
  'code cache',
  'gpucache',
  'shadercache',
  'grshadercache',
  'dawncache',
  'cache2',
  'startupcache'
]);

// 命中任意一段即视为插件/登录数据，禁止清理
const BROWSER_EXCLUDED_SEGMENTS = new Set([
  'extensions',
  'local extension settings',
  'sync extension settings',
  'managed extension settings',
  'extension state',
  'extension rules',
  'extension activity',
  'extension scripts',
  'extension storage',
  'local storage',
  'session storage',
  'indexeddb',
  'service worker',
  'sync data',
  'preferences',
  'secure preferences',
  'login data',
  'web data',
  'cookies',
  'network',
  'history',
  'bookmarks'
]);

function isBrowserCacheDir(dir) {
  if (!dir) return false;
  const resolved = path.resolve(dir);
  const segments = resolved.toLowerCase().split(path.sep);
  if (!BROWSER_CACHE_BASENAMES.has(segments[segments.length - 1])) return false;
  if (segments.some((segment) => BROWSER_EXCLUDED_SEGMENTS.has(segment))) return false;
  const { local, roaming } = envPaths();
  return isInside(resolved, local) || isInside(resolved, roaming);
}

function chromiumTargets() {
  const { local, roaming } = envPaths();
  const targets = [];
  const roots = [
    { label: 'Chrome', dir: path.join(local, 'Google', 'Chrome', 'User Data') },
    { label: 'Edge', dir: path.join(local, 'Microsoft', 'Edge', 'User Data') },
    { label: 'Brave', dir: path.join(local, 'BraveSoftware', 'Brave-Browser', 'User Data') },
    { label: 'Chromium', dir: path.join(local, 'Chromium', 'User Data') }
  ];

  for (const root of roots) {
    if (!fs.existsSync(root.dir)) continue;
    let profiles = [];
    try {
      profiles = fs
        .readdirSync(root.dir, { withFileTypes: true })
        .filter((entry) => entry.isDirectory())
        .map((entry) => entry.name);
    } catch {
      continue;
    }
    for (const profile of profiles) {
      if (profile !== 'Default' && profile !== 'Guest Profile' && !profile.startsWith('Profile ')) continue;
      for (const rel of CHROMIUM_CACHE_DIRS) {
        const dir = path.join(root.dir, profile, ...rel.split('\\'));
        if (!fs.existsSync(dir) || !isBrowserCacheDir(dir)) continue;
        targets.push({ label: `${root.label} · ${profile} · ${rel}`, kind: 'dir', dir, admin: false, guard: 'browser' });
      }
    }
  }

  // Opera 的缓存直接放在配置目录下
  const opera = path.join(roaming, 'Opera Software', 'Opera Stable');
  if (fs.existsSync(opera)) {
    for (const rel of ['Cache', 'Code Cache', 'GPUCache', 'ShaderCache']) {
      const dir = path.join(opera, rel);
      if (!fs.existsSync(dir) || !isBrowserCacheDir(dir)) continue;
      targets.push({ label: `Opera · ${rel}`, kind: 'dir', dir, admin: false, guard: 'browser' });
    }
  }

  // Firefox 的磁盘缓存位于 LocalAppData
  const firefoxRoot = path.join(local, 'Mozilla', 'Firefox', 'Profiles');
  if (fs.existsSync(firefoxRoot)) {
    let profiles = [];
    try {
      profiles = fs
        .readdirSync(firefoxRoot, { withFileTypes: true })
        .filter((entry) => entry.isDirectory())
        .map((entry) => entry.name);
    } catch {
      profiles = [];
    }
    for (const profile of profiles) {
      for (const rel of ['cache2', 'startupCache']) {
        const dir = path.join(firefoxRoot, profile, rel);
        if (!fs.existsSync(dir) || !isBrowserCacheDir(dir)) continue;
        targets.push({ label: `Firefox · ${profile} · ${rel}`, kind: 'dir', dir, admin: false, guard: 'browser' });
      }
    }
  }

  return targets;
}

function categoryDefs() {
  const { sysRoot, local, programData, userTemp } = envPaths();
  return [
    {
      id: 'windows-temp',
      name: 'Windows 临时目录',
      desc: '系统级临时文件与更新残留，通常由 SYSTEM 或安装程序创建。',
      risk: 'low',
      safe: false,
      admin: true,
      targets: [{ label: 'Windows\\Temp', kind: 'dir', dir: path.join(sysRoot, 'Temp'), admin: true }]
    },
    {
      id: 'user-temp',
      name: '当前用户临时目录',
      desc: '当前账户产生的临时文件，正在使用中的文件会自动跳过。',
      risk: 'low',
      safe: true,
      admin: false,
      targets: [{ label: '用户 Temp', kind: 'dir', dir: userTemp, admin: false }]
    },
    {
      id: 'recycle-bin',
      name: '回收站',
      desc: '已删除但仍占用磁盘空间的文件，清空后无法恢复。',
      risk: 'medium',
      safe: false,
      admin: false,
      targets: [{ label: '回收站', kind: 'recycle', path: '所有本地磁盘', admin: false }]
    },
    {
      id: 'system-cache',
      name: '系统缓存',
      desc: '缩略图、图标、字体缓存与错误报告，删除后系统会自动重建。',
      risk: 'low',
      safe: true,
      admin: false,
      targets: [
        {
          label: '缩略图 / 图标缓存',
          kind: 'files',
          dir: path.join(local, 'Microsoft', 'Windows', 'Explorer'),
          match: /^(thumbcache_|iconcache_).*\.db$/i,
          admin: false
        },
        {
          label: '系统网络缓存',
          kind: 'dir',
          dir: path.join(local, 'Microsoft', 'Windows', 'INetCache'),
          admin: false
        },
        {
          label: '错误报告（当前用户）',
          kind: 'dir',
          dir: path.join(local, 'Microsoft', 'Windows', 'WER'),
          admin: false
        },
        {
          label: '错误报告（系统）',
          kind: 'dir',
          dir: path.join(programData, 'Microsoft', 'Windows', 'WER'),
          admin: true
        },
        {
          label: '系统字体缓存',
          kind: 'dir',
          dir: path.join(sysRoot, 'ServiceProfiles', 'LocalService', 'AppData', 'Local', 'FontCache'),
          admin: true
        }
      ]
    },
    {
      id: 'browser-cache',
      name: '浏览器缓存',
      desc: '只清理 Cache、Code Cache、GPUCache 等缓存子目录，不会删除扩展、扩展配置、书签、密码或登录数据。',
      risk: 'low',
      safe: true,
      admin: false,
      dynamic: 'browser'
    }
  ];
}

function categoryTargets(def) {
  return def.dynamic === 'browser' ? chromiumTargets() : def.targets || [];
}

/* ---------------------------------------------------------------- 尺寸统计 */

async function measureDir(root) {
  const stack = [root];
  let size = 0;
  let files = 0;
  let errors = 0;
  let entries = 0;
  let truncated = false;

  while (stack.length) {
    const dir = stack.pop();
    let list = [];
    try {
      list = await fsp.readdir(dir, { withFileTypes: true });
    } catch {
      errors += 1;
      continue;
    }
    for (const item of list) {
      entries += 1;
      if (entries > MAX_ENTRIES) {
        truncated = true;
        break;
      }
      const full = path.join(dir, item.name);
      // 跳过符号链接与目录联接，避免扫描跑到别的磁盘
      if (item.isSymbolicLink()) continue;
      if (item.isDirectory()) {
        stack.push(full);
        continue;
      }
      if (!item.isFile()) continue;
      try {
        const stat = await fsp.lstat(full);
        size += stat.size;
        files += 1;
      } catch {
        errors += 1;
      }
    }
    if (truncated) break;
  }

  return { size, files, errors, truncated };
}

async function measureFiles(dir, match) {
  let size = 0;
  let files = 0;
  let errors = 0;
  let list = [];
  try {
    list = await fsp.readdir(dir, { withFileTypes: true });
  } catch {
    return { size, files, errors: 1 };
  }
  for (const item of list) {
    if (!item.isFile() || !match.test(item.name)) continue;
    try {
      const stat = await fsp.lstat(path.join(dir, item.name));
      size += stat.size;
      files += 1;
    } catch {
      errors += 1;
    }
  }
  return { size, files, errors };
}

/* ------------------------------------------------------------- 回收站支持 */

const PS_RECYCLE_SIZE = [
  "$ErrorActionPreference = 'SilentlyContinue'",
  '$size = 0',
  '$count = 0',
  'Get-PSDrive -PSProvider FileSystem | ForEach-Object {',
  "  $bin = Join-Path $_.Root '$Recycle.Bin'",
  '  if (Test-Path -LiteralPath $bin) {',
  '    Get-ChildItem -LiteralPath $bin -Force -Recurse -File | ForEach-Object {',
  '      $size += $_.Length',
  '      $count += 1',
  '    }',
  '  }',
  '}',
  'Write-Output ($size.ToString() + "|" + $count.ToString())'
].join('\n');

const PS_EMPTY_RECYCLE = [
  "$ErrorActionPreference = 'Stop'",
  'try {',
  '  Clear-RecycleBin -Force -ErrorAction Stop',
  "  Write-Output 'ok'",
  '} catch {',
  "  Write-Output ('err:' + $_.Exception.Message)",
  '}'
].join('\n');

function runPowershell(script, timeout = 60000) {
  return new Promise((resolve, reject) => {
    execFile(
      'powershell.exe',
      ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', script],
      { windowsHide: true, timeout, maxBuffer: 8 * 1024 * 1024 },
      (error, stdout, stderr) => {
        if (error) {
          const message = String(stderr || error.message || '').trim();
          reject(new Error(message || 'PowerShell 执行失败'));
          return;
        }
        resolve(String(stdout || ''));
      }
    );
  });
}

async function measureRecycle() {
  const output = await runPowershell(PS_RECYCLE_SIZE, 90000);
  const lines = String(output)
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter(Boolean);
  for (let i = lines.length - 1; i >= 0; i -= 1) {
    const match = /^(\d+)\|(\d+)$/.exec(lines[i]);
    if (match) return { size: Number(match[1]), files: Number(match[2]) };
  }
  return { size: 0, files: 0 };
}

/* ------------------------------------------------------------------ 扫描 */

async function scanCategory(def) {
  const targets = categoryTargets(def);
  const items = [];

  for (const target of targets) {
    if (target.kind === 'recycle') {
      let size = 0;
      let files = 0;
      let note = '';
      try {
        const measured = await measureRecycle();
        size = measured.size;
        files = measured.files;
      } catch (error) {
        note = String(error?.message || error);
      }
      items.push({
        label: target.label,
        path: target.path,
        kind: target.kind,
        admin: Boolean(target.admin),
        exists: true,
        size,
        files,
        errors: note ? 1 : 0,
        note
      });
      continue;
    }

    const exists = Boolean(target.dir) && fs.existsSync(target.dir) && !isProtectedDir(target.dir);
    if (!exists) {
      items.push({
        label: target.label,
        path: target.dir || '',
        kind: target.kind,
        admin: Boolean(target.admin),
        exists: false,
        size: 0,
        files: 0,
        errors: 0
      });
      continue;
    }

    const measured = target.kind === 'files' ? await measureFiles(target.dir, target.match) : await measureDir(target.dir);
    items.push({
      label: target.label,
      path: target.dir,
      kind: target.kind,
      admin: Boolean(target.admin),
      exists: true,
      size: measured.size,
      files: measured.files,
      errors: measured.errors,
      truncated: Boolean(measured.truncated)
    });
  }

  const existing = items.filter((item) => item.exists);
  return {
    id: def.id,
    name: def.name,
    desc: def.desc,
    risk: def.risk,
    safe: Boolean(def.safe),
    admin: Boolean(def.admin),
    targets: items,
    size: existing.reduce((sum, item) => sum + item.size, 0),
    files: existing.reduce((sum, item) => sum + item.files, 0),
    requiresAdmin: existing.some((item) => item.admin),
    available: existing.length > 0
  };
}

async function scanAll(sender) {
  const defs = categoryDefs();
  const categories = [];

  for (let index = 0; index < defs.length; index += 1) {
    const def = defs[index];
    if (sender && !sender.isDestroyed()) {
      sender.send('cleaner:scan-progress', {
        phase: 'start',
        id: def.id,
        index,
        total: defs.length,
        name: def.name
      });
    }
    let category;
    try {
      category = await scanCategory(def);
    } catch (error) {
      category = {
        id: def.id,
        name: def.name,
        desc: def.desc,
        risk: def.risk,
        safe: Boolean(def.safe),
        admin: Boolean(def.admin),
        targets: [],
        size: 0,
        files: 0,
        requiresAdmin: Boolean(def.admin),
        available: false,
        error: String(error?.message || error)
      };
    }
    categories.push(category);
    if (sender && !sender.isDestroyed()) {
      sender.send('cleaner:scan-progress', {
        phase: 'done',
        id: category.id,
        index,
        total: defs.length,
        category
      });
    }
  }

  return {
    isAdmin: Boolean(adminState),
    categories,
    scannedAt: new Date().toISOString()
  };
}

/* ------------------------------------------------------------------ 清理 */

function pushFailure(result, targetPath, error) {
  result.failed += 1;
  if (result.failures.length >= FAILURE_LIMIT) return;
  const code = error?.code;
  let message = String(error?.message || error || '未知错误');
  if (code === 'EPERM') message = '权限不足或文件被占用';
  else if (code === 'EBUSY') message = '文件正在使用中';
  else if (code === 'EACCES') message = '没有访问权限';
  result.failures.push({ path: targetPath, message });
}

async function mapLimit(items, limit, worker) {
  let cursor = 0;
  const size = Math.min(limit, items.length);
  const runners = new Array(size).fill(0).map(async () => {
    while (cursor < items.length) {
      const current = cursor;
      cursor += 1;
      await worker(items[current]);
    }
  });
  await Promise.all(runners);
}

async function cleanTarget(target) {
  const result = {
    label: target.label,
    path: target.kind === 'recycle' ? '$Recycle.Bin' : target.dir || '',
    freed: 0,
    files: 0,
    failed: 0,
    failures: [],
    note: ''
  };

  if (target.admin && !adminState) {
    result.note = '需要管理员权限，已跳过';
    return result;
  }

  if (target.kind === 'recycle') {
    let before = { size: 0, files: 0 };
    try {
      before = await measureRecycle();
    } catch {
      before = { size: 0, files: 0 };
    }
    let message = '';
    try {
      const output = await runPowershell(PS_EMPTY_RECYCLE, 180000);
      const lines = String(output)
        .split(/\r?\n/)
        .map((line) => line.trim())
        .filter(Boolean);
      const last = lines[lines.length - 1] || '';
      if (last.startsWith('err:')) message = last.slice(4).trim();
      // 回收站本来就为空时不算失败
      if (/为空|empty/i.test(message)) message = '';
    } catch (error) {
      message = String(error?.message || error);
    }
    let after = { size: 0, files: 0 };
    try {
      after = await measureRecycle();
    } catch {
      after = { size: 0, files: 0 };
    }
    result.freed = Math.max(0, before.size - after.size);
    result.files = Math.max(0, before.files - after.files);
    if (message) {
      result.failed += 1;
      result.failures.push({ path: '回收站', message });
      result.note = '回收站未能完全清空';
    }
    return result;
  }

  if (!target.dir || isProtectedDir(target.dir) || !fs.existsSync(target.dir)) {
    result.note = '目录不存在';
    return result;
  }

  // 二次校验：浏览器目标必须仍是明确的缓存目录，避免扩展到扩展或登录数据
  if (target.guard === 'browser' && !isBrowserCacheDir(target.dir)) {
    result.note = '不在浏览器缓存白名单内，已跳过';
    return result;
  }

  if (target.kind === 'files') {
    let entries = [];
    try {
      entries = await fsp.readdir(target.dir, { withFileTypes: true });
    } catch (error) {
      pushFailure(result, target.dir, error);
      return result;
    }
    for (const item of entries) {
      if (!item.isFile() || !target.match.test(item.name)) continue;
      const full = path.join(target.dir, item.name);
      try {
        const stat = await fsp.lstat(full);
        await fsp.rm(full, { force: true });
        result.freed += stat.size;
        result.files += 1;
      } catch (error) {
        pushFailure(result, full, error);
      }
    }
  } else {
    const root = path.resolve(target.dir);
    let entries = [];
    try {
      entries = await fsp.readdir(root, { withFileTypes: true });
    } catch (error) {
      pushFailure(result, root, error);
      return result;
    }

    const cleanable = entries.filter((item) => !item.isSymbolicLink());
    await mapLimit(cleanable, 6, async (item) => {
      const full = path.join(root, item.name);
      // 白名单目录内的子项才允许删除
      if (!isInside(full, root)) return;

      let measured = { size: 0, files: 0 };
      try {
        if (item.isDirectory()) measured = await measureDir(full);
        else if (item.isFile()) {
          const stat = await fsp.lstat(full);
          measured = { size: stat.size, files: 1 };
        } else {
          return;
        }
      } catch {
        measured = { size: 0, files: 0 };
      }

      try {
        await fsp.rm(full, { recursive: item.isDirectory(), force: true, maxRetries: 1 });
        result.freed += measured.size;
        result.files += measured.files;
      } catch (error) {
        pushFailure(result, full, error);
      }
    });
  }

  if (result.failed > 0 && !result.note) {
    result.note = '部分文件被占用或无权限，已跳过';
  }
  return result;
}

async function cleanCategories(ids, sender) {
  const wanted = new Set(Array.isArray(ids) ? ids : []);
  const defs = categoryDefs().filter((def) => wanted.has(def.id));
  const summary = {
    freed: 0,
    files: 0,
    failed: 0,
    cleanedAt: new Date().toISOString(),
    categories: []
  };

  for (let index = 0; index < defs.length; index += 1) {
    const def = defs[index];
    if (sender && !sender.isDestroyed()) {
      sender.send('cleaner:clean-progress', {
        phase: 'start',
        id: def.id,
        index,
        total: defs.length,
        name: def.name
      });
    }

    const report = {
      id: def.id,
      name: def.name,
      freed: 0,
      files: 0,
      failed: 0,
      failures: [],
      notes: []
    };

    for (const target of categoryTargets(def)) {
      let targetResult;
      try {
        targetResult = await cleanTarget(target);
      } catch (error) {
        targetResult = {
          label: target.label,
          path: target.path || target.dir || '',
          freed: 0,
          files: 0,
          failed: 1,
          failures: [{ path: target.path || target.dir || target.label, message: String(error?.message || error) }],
          note: ''
        };
      }

      report.freed += targetResult.freed;
      report.files += targetResult.files;
      report.failed += targetResult.failed;
      if (targetResult.note) report.notes.push(`${targetResult.label}：${targetResult.note}`);
      for (const failure of targetResult.failures) {
        if (report.failures.length >= FAILURE_LIMIT) break;
        report.failures.push(failure);
      }
    }

    summary.freed += report.freed;
    summary.files += report.files;
    summary.failed += report.failed;
    summary.categories.push(report);

    if (sender && !sender.isDestroyed()) {
      sender.send('cleaner:clean-progress', {
        phase: 'done',
        id: def.id,
        index,
        total: defs.length,
        report
      });
    }
  }

  return summary;
}

/* --------------------------------------------------- 指定清除（用户目录） */

function userBaseDir() {
  return os.homedir();
}

// 指定清除扫描的三个根：主目录、AppData\Local、AppData\LocalLow、AppData\Roaming
const TARGET_SCOPES = [
  { scope: 'home', label: '主目录', dir: () => os.homedir(), measure: true },
  {
    scope: 'appdata-local',
    label: 'AppData\\Local',
    dir: () => path.join(os.homedir(), 'AppData', 'Local'),
    measure: false
  },
  {
    scope: 'appdata-locallow',
    label: 'AppData\\LocalLow',
    dir: () => path.join(os.homedir(), 'AppData', 'LocalLow'),
    measure: false
  },
  {
    scope: 'appdata-roaming',
    label: 'AppData\\Roaming',
    dir: () => path.join(os.homedir(), 'AppData', 'Roaming'),
    measure: false
  }
];

function dirMapFile() {
  return path.join(app.getAppPath(), 'data', 'dir-map.json');
}

// 读取 dir-map.json；新结构 entries.{home,appdata-local,appdata-locallow,appdata-roaming}，
// 旧结构 entries 直接作为 home，保持向后兼容
function readDirMap() {
  try {
    const raw = JSON.parse(fs.readFileSync(dirMapFile(), 'utf8'));
    const rawEntries = raw && typeof raw.entries === 'object' && raw.entries ? raw.entries : {};
    const entries = {
      home: rawEntries.home || rawEntries,
      'appdata-local': rawEntries['appdata-local'] || {},
      'appdata-locallow': rawEntries['appdata-locallow'] || {},
      'appdata-roaming': rawEntries['appdata-roaming'] || {}
    };
    return {
      entries,
      protected: raw && typeof raw.protected === 'object' && raw.protected ? raw.protected : {}
    };
  } catch {
    return {
      entries: { home: {}, 'appdata-local': {}, 'appdata-locallow': {}, 'appdata-roaming': {} },
      protected: {}
    };
  }
}

function protectedNameMap(map) {
  const result = new Map();
  for (const key of ['desktop', 'documents', 'downloads', 'pictures', 'videos', 'music']) {
    try {
      result.set(path.basename(app.getPath(key)).toLowerCase(), '个人文件夹，禁止清理');
    } catch {
      /* 系统路径不可用时跳过 */
    }
  }
  result.set('appdata', '系统应用数据目录，禁止清理');
  for (const [name, reason] of Object.entries(map.protected || {})) {
    result.set(String(name).toLowerCase(), String(reason || '受保护目录，禁止清理'));
  }
  return result;
}

function dirRisk(name, meta, protectedMap) {
  const lower = name.toLowerCase();
  if (protectedMap.has(lower) || lower.startsWith('onedrive')) return 'protected';
  if (!meta) return 'unmapped';
  if (meta.risk === 'sensitive') return 'sensitive';
  if (meta.risk === 'caution') return 'caution';
  return 'normal';
}

function validChildName(base, name) {
  if (typeof name !== 'string' || !name || name === '.' || name === '..') return null;
  if (name.includes('/') || name.includes('\\') || name.includes(':')) return null;
  const full = path.resolve(base, name);
  return path.dirname(full) === path.resolve(base) ? full : null;
}

async function scanScopeDirs(scopeDef, entries, protectedMap, sender, scopeIndex, scopeCount) {
  const base = scopeDef.dir();
  let dirents = [];
  try {
    dirents = await fsp.readdir(base, { withFileTypes: true });
  } catch (error) {
    throw new Error(`无法读取 ${base}：${error.message || error}`);
  }

  const candidates = [];
  for (const dirent of dirents) {
    if (!dirent.isDirectory() || dirent.isSymbolicLink()) continue;
    const full = path.join(base, dirent.name);
    let stat = null;
    try {
      stat = await fsp.lstat(full);
    } catch {
      continue;
    }
    if (!stat.isDirectory() || stat.isSymbolicLink()) continue;
    candidates.push({ name: dirent.name, full, mtime: stat.mtime.toISOString() });
  }

  if (sender && !sender.isDestroyed()) {
    sender.send('cleaner:target-progress', {
      phase: 'scope-start',
      scope: scopeDef.scope,
      label: scopeDef.label,
      total: candidates.length,
      scopeIndex,
      scopeCount
    });
  }

  const out = new Array(candidates.length);
  let cursor = 0;
  let done = 0;
  const runner = async () => {
    while (cursor < candidates.length) {
      const index = cursor;
      cursor += 1;
      const item = candidates[index];
      const meta = entries[item.name] || null;
      const risk = dirRisk(item.name, meta, protectedMap);
      const advice = meta && ['safe', 'caution', 'avoid'].includes(meta.advice) ? meta.advice : 'caution';
      const blocked = risk === 'protected' || risk === 'sensitive' || advice === 'avoid';

      let size = null;
      let files = null;
      let errors = 0;
      let truncated = false;
      // AppData 三个根只做识别展示，不做递归大小统计
      if (!blocked && scopeDef.measure) {
        const measured = await measureDir(item.full);
        size = measured.size;
        files = measured.files;
        errors = measured.errors;
        truncated = Boolean(measured.truncated);
      }

      out[index] = {
        name: item.name,
        scope: scopeDef.scope,
        displayName: meta && meta.name ? meta.name : item.name,
        description: meta && meta.description ? meta.description : '',
        category: meta && meta.category ? meta.category : '',
        type: meta && meta.type ? meta.type : '',
        advice,
        reason: meta && meta.reason ? meta.reason : '',
        mapped: Boolean(meta),
        risk,
        blocked,
        protectReason:
          risk === 'protected'
            ? protectedMap.get(item.name.toLowerCase()) || '受保护目录，禁止清理'
            : risk === 'sensitive'
              ? '敏感目录，禁止清理'
              : advice === 'avoid'
                ? '删除建议为不建议删除，已禁止勾选'
                : '',
        size,
        files,
        errors,
        truncated,
        mtime: item.mtime
      };

      done += 1;
      if (sender && !sender.isDestroyed()) {
        sender.send('cleaner:target-progress', {
          phase: 'done',
          index: done,
          total: candidates.length,
          name: item.name,
          scope: scopeDef.scope,
          label: scopeDef.label,
          scopeIndex,
          scopeCount
        });
      }
    }
  };
  await Promise.all(new Array(Math.min(3, Math.max(1, candidates.length))).fill(0).map(runner));

  return out
    .filter(Boolean)
    .sort((a, b) => (b.size || 0) - (a.size || 0) || a.name.localeCompare(b.name, 'zh-Hans-CN'));
}

async function scanUserDirs(sender) {
  const map = readDirMap();
  const protectedMap = protectedNameMap(map);
  const roots = [];

  for (let index = 0; index < TARGET_SCOPES.length; index += 1) {
    const scopeDef = TARGET_SCOPES[index];
    const scopeEntries = map.entries[scopeDef.scope] || {};
    try {
      const entries = await scanScopeDirs(
        scopeDef,
        scopeEntries,
        protectedMap,
        sender,
        index,
        TARGET_SCOPES.length
      );
      roots.push({ scope: scopeDef.scope, label: scopeDef.label, dir: scopeDef.dir(), entries, error: '' });
    } catch (error) {
      // 主目录读不到时直接报错；AppData 子根缺失时保留分组并标注原因
      if (scopeDef.scope === 'home') throw error;
      roots.push({
        scope: scopeDef.scope,
        label: scopeDef.label,
        dir: scopeDef.dir(),
        entries: [],
        error: String(error?.message || error || '无法读取目录')
      });
    }
  }

  return {
    baseDir: userBaseDir(),
    mapFile: dirMapFile(),
    roots,
    scannedAt: new Date().toISOString()
  };
}

async function trashUserDirs(scope, names, sender) {
  const scopeDef = TARGET_SCOPES.find((item) => item.scope === scope);
  if (!scopeDef) {
    return { error: 'invalid-scope', message: '清理范围不合法' };
  }
  const base = scopeDef.dir();
  const map = readDirMap();
  const protectedMap = protectedNameMap(map);
  const scopeEntries = map.entries[scopeDef.scope] || {};
  const list = (Array.isArray(names) ? names : []).slice(0, 200);
  const summary = {
    scope: scopeDef.scope,
    label: scopeDef.label,
    baseDir: base,
    moved: 0,
    failed: 0,
    totalSize: 0,
    trashed: [],
    failures: []
  };

  for (let index = 0; index < list.length; index += 1) {
    const raw = list[index];
    if (sender && !sender.isDestroyed()) {
      sender.send('cleaner:target-progress', {
        phase: 'trash',
        scope: scopeDef.scope,
        label: scopeDef.label,
        index: index + 1,
        total: list.length,
        name: raw
      });
    }
    const full = validChildName(base, raw);
    if (!full) {
      summary.failed += 1;
      summary.failures.push({ name: String(raw), message: '目录名不合法' });
      continue;
    }

    const lower = raw.toLowerCase();
    if (protectedMap.has(lower) || lower.startsWith('onedrive')) {
      summary.failed += 1;
      summary.failures.push({ name: raw, message: '受保护目录，禁止清理' });
      continue;
    }
    const meta = scopeEntries[raw];
    if (meta && meta.risk === 'sensitive') {
      summary.failed += 1;
      summary.failures.push({ name: raw, message: '敏感目录，禁止清理' });
      continue;
    }
    if (meta && meta.advice === 'avoid') {
      summary.failed += 1;
      summary.failures.push({ name: raw, message: '不建议删除的目录，禁止清理' });
      continue;
    }

    let stat = null;
    try {
      stat = await fsp.lstat(full);
    } catch {
      summary.failed += 1;
      summary.failures.push({ name: raw, message: '目录不存在' });
      continue;
    }
    if (!stat.isDirectory() || stat.isSymbolicLink()) {
      summary.failed += 1;
      summary.failures.push({ name: raw, message: '不是可清理的目录' });
      continue;
    }

    let measured = { size: 0, files: 0 };
    try {
      measured = await measureDir(full);
    } catch {
      measured = { size: 0, files: 0 };
    }

    try {
      // 移入回收站，保留还原机会
      await shell.trashItem(full);
      summary.moved += 1;
      summary.totalSize += measured.size;
      summary.trashed.push({
        name: raw,
        displayName: meta && meta.name ? meta.name : raw,
        size: measured.size,
        files: measured.files
      });
    } catch (error) {
      summary.failed += 1;
      summary.failures.push({ name: raw, message: String(error?.message || error || '移入回收站失败') });
    }
  }

  return summary;
}

/* ------------------------------------------------------------------ 主题 */

function launcherTheme() {
  const file = path.join(app.getPath('appData'), '清砚', 'settings.json');
  try {
    const raw = JSON.parse(fs.readFileSync(file, 'utf8'));
    if (THEMES.includes(raw.theme)) return raw.theme;
  } catch {
    /* 启动器还没写过设置时用默认主题 */
  }
  return DEFAULT_THEME;
}

function themeFile() {
  return path.join(app.getPath('userData'), 'settings.json');
}

function readTheme() {
  try {
    const raw = JSON.parse(fs.readFileSync(themeFile(), 'utf8'));
    if (THEMES.includes(raw.theme)) return raw.theme;
  } catch {
    /* 首次运行：跟随清砚当前主题 */
  }
  return launcherTheme();
}

function saveTheme(theme) {
  try {
    fs.mkdirSync(path.dirname(themeFile()), { recursive: true });
    const temp = `${themeFile()}.tmp`;
    fs.writeFileSync(temp, JSON.stringify({ theme }, null, 2), 'utf8');
    fs.renameSync(temp, themeFile());
  } catch {
    /* 写入失败只影响下次启动的默认主题 */
  }
  return theme;
}

/* ------------------------------------------------------------------ 权限 */

function detectAdmin() {
  return new Promise((resolve) => {
    execFile('net', ['session'], { windowsHide: true }, (error) => resolve(!error));
  });
}

/* ------------------------------------------------------------------ 窗口 */

function windowIcon() {
  const icon = path.join(app.getAppPath(), 'build', 'icon.png');
  return fs.existsSync(icon) ? icon : undefined;
}

function createWindow() {
  mainWindow = new BrowserWindow({
    width: 1180,
    height: 792,
    minWidth: 1024,
    minHeight: 680,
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
  mainWindow.loadFile(path.join(__dirname, 'src', 'renderer', 'index.html'));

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

  mainWindow.on('closed', () => {
    mainWindow = null;
  });
}

/* ------------------------------------------------------------------- IPC */

ipcMain.handle('cleaner:info', () => ({
  name: APP_NAME,
  version: app.getVersion(),
  isAdmin: Boolean(adminState),
  theme: readTheme(),
  themes: THEMES,
  platform: `${process.platform} ${process.arch}`,
  tempPath: envPaths().userTemp,
  homeDir: userBaseDir()
}));

ipcMain.handle('cleaner:catalog', () =>
  categoryDefs().map((def) => ({
    id: def.id,
    name: def.name,
    desc: def.desc,
    risk: def.risk,
    safe: Boolean(def.safe),
    admin: Boolean(def.admin)
  }))
);

ipcMain.handle('cleaner:scan', async (event) => {
  if (scanning || cleaning) return { error: 'busy', message: '正在执行其他任务，请稍候' };
  scanning = true;
  try {
    return await scanAll(event.sender);
  } finally {
    scanning = false;
  }
});

ipcMain.handle('cleaner:clean', async (event, ids) => {
  if (scanning || cleaning) return { error: 'busy', message: '正在执行其他任务，请稍候' };
  const known = new Set(categoryDefs().map((def) => def.id));
  const selected = (Array.isArray(ids) ? ids : []).filter((id) => known.has(id));
  if (!selected.length) return { error: 'empty', message: '没有可清理的分类' };

  cleaning = true;
  try {
    return await cleanCategories(selected, event.sender);
  } finally {
    cleaning = false;
  }
});

ipcMain.handle('cleaner:open-target', async (_event, id) => {
  const def = categoryDefs().find((item) => item.id === id);
  if (!def) return { ok: false, message: '分类不存在' };
  const target = categoryTargets(def).find((item) => item.dir && fs.existsSync(item.dir));
  if (!target) return { ok: false, message: '目录不存在' };
  const error = await shell.openPath(target.dir);
  return { ok: !error, message: error };
});

ipcMain.handle('cleaner:target-scan', async (event) => {
  if (targetScanning || targetTrashing) return { error: 'busy', message: '正在处理指定清除任务，请稍候' };
  targetScanning = true;
  try {
    return await scanUserDirs(event.sender);
  } finally {
    targetScanning = false;
  }
});

ipcMain.handle('cleaner:target-trash', async (event, scope, names) => {
  if (targetScanning || targetTrashing) return { error: 'busy', message: '正在处理指定清除任务，请稍候' };
  targetTrashing = true;
  try {
    return await trashUserDirs(scope, names, event.sender);
  } finally {
    targetTrashing = false;
  }
});

ipcMain.handle('cleaner:target-open', async (_event, scope, name) => {
  const scopeDef = TARGET_SCOPES.find((item) => item.scope === scope);
  if (!scopeDef) return { ok: false, message: '扫描范围不合法' };
  const full = validChildName(scopeDef.dir(), name);
  if (!full) return { ok: false, message: '目录名不合法' };
  if (!fs.existsSync(full)) return { ok: false, message: '目录不存在' };
  const error = await shell.openPath(full);
  return { ok: !error, message: error };
});

ipcMain.handle('cleaner:target-open-base', async (_event, scope) => {
  const scopeDef = TARGET_SCOPES.find((item) => item.scope === scope) || TARGET_SCOPES[0];
  const error = await shell.openPath(scopeDef.dir());
  return { ok: !error, message: error };
});

ipcMain.handle('cleaner:relaunch-admin', () => {
  return new Promise((resolve) => {
    const quote = (value) => `'${String(value).replace(/'/g, "''")}'`;
    const command = app.isPackaged
      ? `Start-Process -FilePath ${quote(process.execPath)} -Verb RunAs`
      : `Start-Process -FilePath ${quote(process.execPath)} -ArgumentList @(${quote(app.getAppPath())}) -Verb RunAs`;

    execFile(
      'powershell.exe',
      ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', command],
      { windowsHide: true },
      (error, _stdout, stderr) => {
        if (error) {
          const message = String(stderr || error.message || '').trim();
          resolve({
            ok: false,
            message: /canceled|cancelled|取消/i.test(message)
              ? '已取消管理员授权'
              : message || '无法提权，请手动右键以管理员身份运行'
          });
          return;
        }
        resolve({ ok: true });
        setTimeout(() => app.quit(), 400);
      }
    );
  });
});

ipcMain.handle('cleaner:theme', () => ({ theme: readTheme(), themes: THEMES }));

ipcMain.handle('cleaner:set-theme', (_event, theme) => {
  const next = THEMES.includes(theme) ? theme : DEFAULT_THEME;
  saveTheme(next);
  return { theme: next };
});

ipcMain.on('window:minimize', () => mainWindow?.minimize());
ipcMain.on('window:toggle-maximize', () => {
  if (!mainWindow) return;
  if (mainWindow.isMaximized()) mainWindow.unmaximize();
  else mainWindow.maximize();
});
ipcMain.on('window:close', () => mainWindow?.close());

/* ----------------------------------------------------------------- 启动 */

app.on('second-instance', () => {
  if (!mainWindow || mainWindow.isDestroyed()) return;
  if (mainWindow.isMinimized()) mainWindow.restore();
  mainWindow.show();
  mainWindow.focus();
});

app.whenReady().then(async () => {
  adminState = await detectAdmin();
  createWindow();
});

app.on('window-all-closed', () => {
  app.quit();
});
