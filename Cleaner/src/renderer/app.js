'use strict';

const api = window.cleaner;

const THEMES = ['midnight', 'graphite', 'ocean', 'lavender', 'sakura', 'dawn', 'forest', 'neon'];

const RISK_META = {
  low: { label: '低风险', tone: 'low' },
  medium: { label: '中风险', tone: 'medium' },
  high: { label: '高风险', tone: 'high' }
};

const ADVICE_META = {
  safe: { label: '可安全删除', className: 'advice-safe' },
  caution: { label: '谨慎删除', className: 'advice-caution' },
  avoid: { label: '不建议删除', className: 'advice-avoid' }
};

const ICONS = {
  'windows-temp': `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <rect x="3.4" y="4.6" width="17.2" height="14.8" rx="3.4" stroke="currentColor" stroke-width="1.5" />
      <path d="M3.4 9.2h17.2" stroke="currentColor" stroke-width="1.5" />
      <circle cx="6.4" cy="6.9" r="0.8" fill="currentColor" />
      <circle cx="9.2" cy="6.9" r="0.8" fill="currentColor" />
    </svg>`,
  'user-temp': `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <circle cx="12" cy="8.4" r="3.6" stroke="currentColor" stroke-width="1.5" />
      <path d="M4.8 20a7.2 7.2 0 0114.4 0" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" />
    </svg>`,
  'recycle-bin': `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <path d="M4.6 7h14.8M9.6 7V4.8h4.8V7M6.4 7l.9 12.2a1.6 1.6 0 001.6 1.5h6.2a1.6 1.6 0 001.6-1.5L17.6 7" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" />
      <path d="M10.4 10.8v6M13.6 10.8v6" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" />
    </svg>`,
  'system-cache': `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <ellipse cx="12" cy="6.4" rx="7.2" ry="2.8" stroke="currentColor" stroke-width="1.5" />
      <path d="M4.8 6.4v5.2c0 1.55 3.22 2.8 7.2 2.8s7.2-1.25 7.2-2.8V6.4" stroke="currentColor" stroke-width="1.5" />
      <path d="M4.8 11.6v5.2c0 1.55 3.22 2.8 7.2 2.8s7.2-1.25 7.2-2.8v-5.2" stroke="currentColor" stroke-width="1.5" />
    </svg>`,
  'browser-cache': `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <circle cx="12" cy="12" r="8.2" stroke="currentColor" stroke-width="1.5" />
      <path d="M3.9 12h16.2M12 3.8c2.2 2.3 3.4 5.1 3.4 8.2s-1.2 5.9-3.4 8.2c-2.2-2.3-3.4-5.1-3.4-8.2S9.8 6.1 12 3.8z" stroke="currentColor" stroke-width="1.4" />
    </svg>`
};

const CHECK_SVG = `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true"><path d="M5.4 12.4l4.2 4.2L18.8 7" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round" /></svg>`;
const FOLDER_SVG = `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true"><path d="M3.6 7.4a1.8 1.8 0 011.8-1.8h4l2 2.4h7.2a1.8 1.8 0 011.8 1.8v8.4a1.8 1.8 0 01-1.8 1.8H5.4a1.8 1.8 0 01-1.8-1.8V7.4z" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round" /></svg>`;
const OPEN_SVG = `<svg viewBox="0 0 24 24" fill="none" aria-hidden="true"><path d="M13.4 4.8h5.8v5.8M19 5.2l-7.4 7.4" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" /><path d="M18.4 13.6v4.6a1.8 1.8 0 01-1.8 1.8H5.8A1.8 1.8 0 014 18.2V7.4a1.8 1.8 0 011.8-1.8h4.6" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" /></svg>`;

const state = {
  mode: 'simple',
  isAdmin: false,
  catalog: [],
  categories: new Map(),
  selected: new Set(),
  selectionInitialized: false,
  scanning: false,
  cleaning: false,
  scanDone: false,
  scannedAt: '',
  scanPercent: 0,
  scanText: '准备中…',
  cleanPercent: 0,
  cleanText: '准备中…',
  theme: 'midnight',
  version: '0.1.0',
  target: {
    baseDir: '',
    mapFile: '',
    roots: [],
    activeScope: 'home',
    query: '',
    selected: {
      home: new Set(),
      'appdata-local': new Set(),
      'appdata-locallow': new Set(),
      'appdata-roaming': new Set()
    },
    sort: 'size',
    scanning: false,
    trashing: false,
    scanDone: false,
    scannedAt: '',
    percent: 0,
    text: '准备中…'
  }
};

let pendingAction = '';
let pendingScope = '';
let pendingIds = [];
let pendingNames = [];

const $ = (id) => document.getElementById(id);

/* ------------------------------------------------------------------ 工具 */

function fmtBytes(bytes) {
  const value = Number(bytes) || 0;
  if (value <= 0) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let size = value;
  let unit = 0;
  while (size >= 1024 && unit < units.length - 1) {
    size /= 1024;
    unit += 1;
  }
  const digits = size >= 100 || unit === 0 ? 0 : 1;
  return `${size.toFixed(digits)} ${units[unit]}`;
}

function fmtNum(value) {
  return (Number(value) || 0).toLocaleString('zh-CN');
}

function escapeHtml(value) {
  return String(value ?? '').replace(/[&<>"']/g, (char) => {
    if (char === '&') return '&amp;';
    if (char === '<') return '&lt;';
    if (char === '>') return '&gt;';
    if (char === '"') return '&quot;';
    return '&#39;';
  });
}

function formatTime(iso) {
  const date = iso ? new Date(iso) : new Date();
  if (Number.isNaN(date.getTime())) return '';
  return date.toLocaleTimeString('zh-CN', { hour12: false });
}

function formatDate(iso) {
  const date = iso ? new Date(iso) : null;
  if (!date || Number.isNaN(date.getTime())) return '—';
  return date.toLocaleString('zh-CN', {
    year: 'numeric',
    month: '2-digit',
    day: '2-digit',
    hour: '2-digit',
    minute: '2-digit',
    hour12: false
  });
}

function setStatus(text, tone = 'ok') {
  $('statusText').textContent = text;
  const dot = $('statusDot');
  dot.className = 'dot';
  if (tone === 'busy') dot.classList.add('is-busy');
  if (tone === 'warn') dot.classList.add('is-warn');
}

function categoryMeta(id) {
  return state.catalog.find((item) => item.id === id) || null;
}

function safeCategories() {
  // 简单模式只推荐「可安全删除」的低风险分类，谨慎项不参与自动清理
  return state.catalog
    .filter((meta) => meta.safe && meta.risk === 'low')
    .map((meta) => state.categories.get(meta.id))
    .filter((cat) => cat && cat.available && cat.size > 0);
}

function selectedCategories() {
  return [...state.selected]
    .map((id) => state.categories.get(id))
    .filter((cat) => cat && cat.available);
}

function busy() {
  return state.scanning || state.cleaning;
}

/* ------------------------------------------------------------------ 主题 */

function applyTheme(theme) {
  const next = THEMES.includes(theme) ? theme : 'midnight';
  state.theme = next;
  document.documentElement.dataset.theme = next;
  document.querySelectorAll('.theme-dot').forEach((dot) => {
    dot.classList.toggle('is-active', dot.dataset.theme === next);
  });
}

async function chooseTheme(theme) {
  applyTheme(theme);
  try {
    await api.setTheme(theme);
  } catch {
    /* 主题写入失败时保持当前会话外观 */
  }
}

/* ------------------------------------------------------------------ 权限 */

function updateAdminUI() {
  const admin = state.isAdmin;
  $('adminDot').classList.toggle('is-ok', admin);
  $('adminLabel').textContent = admin ? '管理员权限' : '普通用户';
  $('adminText').textContent = admin
    ? '系统临时目录与字体缓存等受保护项目也可以清理。'
    : '标记为「需管理员」的分类会被跳过，提权后可重新扫描。';
  $('elevateBtn').hidden = admin;
  $('advBanner').hidden = admin;
  $('statusRight').textContent = `${admin ? '管理员' : '普通用户'} · v${state.version}`;
}

/* ------------------------------------------------------------------ 视图 */

const MODE_TEXT = {
  simple: ['简单模式', '一键扫描并清理安全项'],
  advanced: ['高级模式', '逐项检查风险后再清理'],
  target: ['指定清除', '清理用户目录下的残留目录']
};

function setMode(mode) {
  if (!MODE_TEXT[mode]) return;
  state.mode = mode;
  renderAll();
  if (mode === 'target' && !state.target.scanDone && !state.target.scanning && !state.target.trashing) {
    scanTargets();
  }
}

function updateModeView() {
  const mode = state.mode;
  document.getElementById('app').dataset.mode = mode;
  document.querySelectorAll('.nav-item').forEach((item) => {
    item.classList.toggle('is-active', item.dataset.mode === mode);
  });
  $('viewSimple').hidden = mode !== 'simple';
  $('viewAdvanced').hidden = mode !== 'advanced';
  $('viewTarget').hidden = mode !== 'target';

  const [title, subtitle] = MODE_TEXT[mode];
  $('pageTitle').textContent = title;
  $('pageSubtitle').textContent = subtitle;

  $('topTools').innerHTML = mode === 'advanced' ? '<button class="btn ghost small" id="toolsRescan">重新扫描</button>' : '';
}

/* ------------------------------------------------------------- 简单模式 */

function renderSimple() {
  const cats = safeCategories();
  const total = cats.reduce((sum, cat) => sum + cat.size, 0);
  const totalFiles = cats.reduce((sum, cat) => sum + cat.files, 0);

  if (!state.scanDone) {
    $('simpleSize').textContent = state.scanning ? '扫描中…' : '—';
    $('simpleMeta').textContent = state.scanning ? '正在检查可清理项' : '尚未扫描';
  } else {
    $('simpleSize').textContent = fmtBytes(total);
    $('simpleMeta').textContent = `${cats.length} 个分类 · ${fmtNum(totalFiles)} 个文件 · ${formatTime(state.scannedAt)} 更新`;
  }

  const primary = $('simplePrimary');
  let label = '一键扫描';
  let disabled = false;

  if (state.scanning) {
    label = '扫描中…';
    disabled = true;
  } else if (state.cleaning) {
    label = '清理中…';
    disabled = true;
  } else if (!state.scanDone) {
    label = '一键扫描';
  } else if (total > 0) {
    label = `清理推荐项 · ${fmtBytes(total)}`;
  } else {
    label = '无需清理';
    disabled = true;
  }

  primary.textContent = label;
  primary.disabled = disabled;

  $('simpleRescan').hidden = !state.scanDone;
  $('simpleRescan').disabled = busy();

  $('safeCount').textContent = state.scanDone
    ? `${cats.length} 项`
    : state.scanning
      ? '扫描中…'
      : '等待扫描';

  const list = $('simpleList');
  if (state.scanning && !state.scanDone) {
    list.innerHTML = '<div class="safe-empty">正在扫描可安全清理的项目，请稍候…</div>';
    return;
  }
  if (!state.scanDone) {
    list.innerHTML = '<div class="safe-empty">点击「一键扫描」开始检查临时文件与浏览器缓存。</div>';
    return;
  }
  if (!cats.length) {
    list.innerHTML = '<div class="safe-empty">没有检测到可安全清理的项目，磁盘很干净。</div>';
    return;
  }

  list.innerHTML = cats
    .map((cat) => {
      const risk = RISK_META[cat.risk] || RISK_META.low;
      return `<div class="safe-item">
        <span class="safe-tick">${CHECK_SVG}</span>
        <div class="safe-body">
          <strong>${escapeHtml(cat.name)}</strong>
          <p>${escapeHtml(cat.desc)} · ${risk.label}</p>
        </div>
        <span class="safe-size">${fmtBytes(cat.size)}</span>
      </div>`;
    })
    .join('');
}

/* ------------------------------------------------------------- 高级模式 */

function cardHtml(meta) {
  const cat = state.categories.get(meta.id);
  const risk = RISK_META[(cat && cat.risk) || meta.risk] || RISK_META.low;
  const requiresAdmin = cat ? cat.requiresAdmin : meta.admin;
  const available = cat ? cat.available : false;
  const checked = state.selected.has(meta.id);
  const paths = cat && cat.available ? cat.targets.filter((target) => target.exists) : [];
  const primaryPath = paths.length ? paths[0].path : cat ? '未检测到目录' : '等待扫描';
  const filesText = cat
    ? cat.available
      ? `${fmtNum(cat.files)} 个文件`
      : '目录不存在，已跳过'
    : state.scanning
      ? '扫描中…'
      : '等待扫描';
  const sizeText = cat ? (cat.available ? fmtBytes(cat.size) : '—') : '—';

  const adminPill = requiresAdmin
    ? `<span class="pill admin ${state.isAdmin ? 'is-ok' : ''}">${state.isAdmin ? '含管理员项' : '需管理员'}</span>`
    : '';

  const detailList =
    paths.length > 1
      ? `<details class="cat-paths">
          <summary>查看全部 ${paths.length} 个路径</summary>
          <ul>
            ${paths
              .map(
                (target) =>
                  `<li title="${escapeHtml(target.path)}"><span>${escapeHtml(target.path)}</span><em>${fmtBytes(target.size)}</em></li>`
              )
              .join('')}
          </ul>
        </details>`
      : '';

  return `<article class="cat ${checked ? 'is-selected' : ''} ${available ? '' : 'is-unavailable'}" data-id="${meta.id}">
    <input class="cat-check" type="checkbox" ${checked ? 'checked' : ''} ${available && !busy() ? '' : 'disabled'} aria-label="选择${escapeHtml(meta.name)}" />
    <div class="cat-body">
      <div class="cat-head">
        <strong>${escapeHtml(cat ? cat.name : meta.name)}</strong>
        <span class="pill risk-${risk.tone}">${risk.label}</span>
        ${adminPill}
      </div>
      <p class="cat-desc">${escapeHtml(cat ? cat.desc : meta.desc)}</p>
      <div class="cat-meta">
        <span class="cat-size">${sizeText}</span>
        <span class="cat-files">${filesText}</span>
      </div>
      <div class="cat-path">
        ${FOLDER_SVG}
        <span title="${escapeHtml(primaryPath)}">${escapeHtml(primaryPath)}</span>
      </div>
      ${detailList}
    </div>
    <button class="cat-open" data-open="${meta.id}" title="打开目录" aria-label="打开目录" ${paths.length ? '' : 'disabled'}>${OPEN_SVG}</button>
  </article>`;
}

function renderCards() {
  const container = $('categories');
  if (!state.catalog.length) {
    container.innerHTML = new Array(5).fill('<div class="cat-skeleton"></div>').join('');
    return;
  }
  container.innerHTML = state.catalog
    .map((meta) => {
      if (!state.categories.has(meta.id) && state.scanning) return '<div class="cat-skeleton"></div>';
      return cardHtml(meta);
    })
    .join('');
}

function renderAdvancedSummary() {
  const cats = selectedCategories();
  const total = cats.reduce((sum, cat) => sum + cat.size, 0);
  const files = cats.reduce((sum, cat) => sum + cat.files, 0);

  $('advSelectedSize').textContent = fmtBytes(total);
  $('advSelectedCount').textContent = cats.length
    ? `已选 ${cats.length} 项 · ${fmtNum(files)} 个文件`
    : '未选择清理项';

  $('advClean').disabled = !cats.length || busy();

  const selectable = state.catalog
    .map((meta) => state.categories.get(meta.id))
    .filter((cat) => cat && cat.available);
  const allSelected = selectable.length > 0 && selectable.every((cat) => state.selected.has(cat.id));
  $('advSelectAll').textContent = allSelected ? '取消全选' : '全选';
  $('advSelectAll').disabled = busy() || !selectable.length;
}

/* ------------------------------------------------------------------ 进度 */

function renderProgress() {
  const active = busy();
  const percent = state.cleaning ? state.cleanPercent : state.scanPercent;
  const text = state.cleaning ? state.cleanText : state.scanText;

  for (const [wrapId, barId, textId] of [
    ['simpleProgress', 'simpleBar', 'simpleProgressText'],
    ['advProgress', 'advBar', 'advProgressText']
  ]) {
    const wrap = $(wrapId);
    wrap.hidden = !active;
    if (active) {
      $(barId).style.width = `${Math.max(2, Math.min(100, percent))}%`;
      $(textId).textContent = text;
    }
  }
}

/* ------------------------------------------------------------------ 汇总 */

function renderAll() {
  updateModeView();
  updateAdminUI();
  renderSimple();
  renderCards();
  renderAdvancedSummary();
  renderProgress();
  renderTarget();
}

/* ------------------------------------------------------------------ 扫描 */

async function scan(quiet = false) {
  if (busy()) return;
  const hadScan = state.scanDone;
  state.scanning = true;
  state.scanDone = false;
  state.scanPercent = 3;
  state.scanText = quiet ? '正在刷新可清理项…' : '正在扫描可清理项…';
  renderAll();
  setStatus(quiet ? '正在刷新…' : '正在扫描可清理项…', 'busy');

  try {
    const result = await api.scan();
    if (result && result.error) throw new Error(result.message || result.error);

    state.isAdmin = Boolean(result.isAdmin);
    state.categories = new Map((result.categories || []).map((cat) => [cat.id, cat]));
    state.scanDone = true;
    state.scannedAt = result.scannedAt || new Date().toISOString();

    const available = new Set(
      (result.categories || [])
        .filter((cat) => cat.available && cat.size > 0 && (!cat.requiresAdmin || state.isAdmin))
        .map((cat) => cat.id)
    );
    if (state.selectionInitialized) {
      state.selected = new Set([...state.selected].filter((id) => available.has(id)));
    } else {
      state.selected = new Set(available);
      state.selectionInitialized = true;
    }

    const total = safeCategories().reduce((sum, cat) => sum + cat.size, 0);
    setStatus(`扫描完成 · 可安全清理 ${fmtBytes(total)}`, 'ok');
  } catch (error) {
    state.scanDone = hadScan;
    setStatus(`扫描失败：${error.message || error}`, 'warn');
  } finally {
    state.scanning = false;
    state.scanPercent = 100;
    state.scanText = '';
    renderAll();
  }
}

/* ------------------------------------------------------------------ 清理 */

function hideResults() {
  $('simpleResult').hidden = true;
  $('simpleResult').innerHTML = '';
  $('advResult').hidden = true;
  $('advResult').innerHTML = '';
}

async function performClean(ids) {
  if (busy() || !ids.length) return;
  state.cleaning = true;
  state.cleanPercent = 3;
  state.cleanText = '正在准备清理…';
  hideResults();
  renderAll();
  setStatus('正在清理…', 'busy');

  let summary = null;
  try {
    const result = await api.clean(ids);
    if (result && result.error) throw new Error(result.message || result.error);
    summary = result;
    renderResult(summary);
    state.selected.clear();
    const failedText = summary.failed ? `，${summary.failed} 项失败` : '';
    setStatus(`清理完成 · 释放 ${fmtBytes(summary.freed)}${failedText}`, summary.failed ? 'warn' : 'ok');
  } catch (error) {
    setStatus(`清理失败：${error.message || error}`, 'warn');
  } finally {
    state.cleaning = false;
    state.cleanPercent = 100;
    state.cleanText = '';
    renderAll();
  }

  if (summary) {
    setTimeout(() => {
      scan(true);
    }, 450);
  }
}

function renderResult(summary) {
  const rows = (summary.categories || [])
    .map((cat) => {
      const notes = cat.notes && cat.notes.length ? `<p class="result-note">${escapeHtml(cat.notes.join('；'))}</p>` : '';
      const failed = cat.failed || 0;
      let failBlock = '';
      if (failed > 0) {
        const items = (cat.failures || [])
          .map(
            (failure) =>
              `<li><span class="mono">${escapeHtml(failure.path)}</span><em>${escapeHtml(failure.message)}</em></li>`
          )
          .join('');
        failBlock = items
          ? `<details class="fail-details"><summary>失败 ${failed} 项，查看明细</summary><ul>${items}</ul></details>`
          : `<p class="result-note">失败 ${failed} 项，未返回具体路径。</p>`;
      }
      return `<div class="result-row">
        <div class="result-row-head"><span>${escapeHtml(cat.name)}</span><strong>${fmtBytes(cat.freed)}</strong></div>
        ${notes}
        ${failBlock}
      </div>`;
    })
    .join('');

  const html = `<div class="result-head">
      <div>
        <h3>清理完成</h3>
        <p class="result-time">${formatTime(summary.cleanedAt)} · 共处理 ${fmtNum(summary.files)} 个文件</p>
      </div>
      <div class="result-freed"><strong>${fmtBytes(summary.freed)}</strong><span>已释放</span></div>
    </div>
    <div class="result-rows">${rows}</div>`;

  for (const id of ['simpleResult', 'advResult']) {
    const panel = $(id);
    panel.innerHTML = html;
    panel.hidden = false;
  }
}

/* ------------------------------------------------------------- 指定清除 */

function targetRoot(scope) {
  return state.target.roots.find((root) => root.scope === scope) || null;
}

function activeRoot() {
  return targetRoot(state.target.activeScope) || state.target.roots[0] || null;
}

function scopeSelection(scope) {
  const t = state.target;
  if (!t.selected[scope]) t.selected[scope] = new Set();
  return t.selected[scope];
}

function sortedRootEntries(root) {
  const t = state.target;
  const list = root ? [...root.entries] : [];
  // AppData 三个根不统计大小，固定按名称排序
  if (!root || t.sort === 'name' || root.scope !== 'home') {
    list.sort((a, b) => a.displayName.localeCompare(b.displayName, 'zh-Hans-CN'));
  } else {
    list.sort(
      (a, b) => (b.size || 0) - (a.size || 0) || a.displayName.localeCompare(b.displayName, 'zh-Hans-CN')
    );
  }
  return list;
}

// 搜索匹配原始目录名、中文显示名与用途说明，不区分大小写
function filteredRootEntries(root) {
  const list = sortedRootEntries(root);
  const keyword = state.target.query.trim().toLowerCase();
  if (!keyword) return list;
  return list.filter((entry) => {
    return [entry.name, entry.displayName, entry.description].some((value) =>
      String(value || '').toLowerCase().includes(keyword)
    );
  });
}

function dirRowHtml(entry) {
  const t = state.target;
  const checked = scopeSelection(entry.scope || t.activeScope).has(entry.name);
  const disabled = entry.blocked || entry.advice === 'avoid' || t.scanning || t.trashing;
  const advice = ADVICE_META[entry.advice] || ADVICE_META.caution;
  const pills = [];
  if (entry.type) pills.push(`<span class="pill type">${escapeHtml(entry.type)}</span>`);
  pills.push(
    `<span class="pill ${advice.className}" title="${escapeHtml(entry.reason || advice.label)}">${advice.label}</span>`
  );
  if (entry.risk === 'protected') pills.push('<span class="pill admin">受保护</span>');
  if (entry.risk === 'unmapped') pills.push('<span class="pill muted">未收录</span>');

  const desc = entry.mapped
    ? entry.description
    : entry.risk === 'protected'
      ? entry.protectReason
      : '尚未收录，可在 data/dir-map.json 中补充中文名与说明。';
  const reason = entry.reason || '';
  const sizeText = entry.size === null || entry.size === undefined ? '—' : fmtBytes(entry.size);
  const title = entry.mapped ? entry.displayName : entry.name;
  const rawLine = entry.mapped
    ? `<p class="dir-name" title="${escapeHtml(entry.name)}">${escapeHtml(entry.name)}</p>`
    : '';
  const className = ['dir-row'];
  if (checked) className.push('is-selected');
  if (entry.blocked) className.push('is-blocked');
  if (entry.advice === 'caution') className.push('is-caution');
  if (entry.advice === 'avoid') className.push('is-avoid');

  return `<article class="${className.join(' ')}" data-name="${escapeHtml(entry.name)}" data-scope="${escapeHtml(
    entry.scope || 'home'
  )}">
    <input class="cat-check" type="checkbox" ${checked ? 'checked' : ''} ${disabled ? 'disabled' : ''} aria-label="选择${escapeHtml(
      entry.name
    )}" />
    <div class="dir-main">
      <div class="dir-title"><strong>${escapeHtml(title)}</strong>${pills.join('')}</div>
      <p class="dir-desc">${escapeHtml(desc)}</p>
      ${reason ? `<p class="dir-reason">${escapeHtml(reason)}</p>` : ''}
      ${rawLine}
    </div>
    <div class="dir-meta">
      <span class="dir-size">${sizeText}</span>
      <span class="dir-time">${formatDate(entry.mtime)}</span>
    </div>
    <button class="cat-open" data-open-dir="${escapeHtml(entry.name)}" title="打开目录" aria-label="打开目录">${OPEN_SVG}</button>
  </article>`;
}

function renderTargetTabs() {
  const t = state.target;
  const box = $('targetTabs');
  if (!t.roots.length) {
    box.hidden = true;
    box.innerHTML = '';
    return;
  }
  box.hidden = false;
  const disabled = t.scanning || t.trashing;
  box.innerHTML = t.roots
    .map((root) => {
      const picked = scopeSelection(root.scope).size;
      const active = root.scope === t.activeScope;
      return `<button type="button" class="target-tab${active ? ' is-active' : ''}" data-scope="${escapeHtml(
        root.scope
      )}" ${disabled ? 'disabled' : ''}>
        <span class="target-tab-label">${escapeHtml(root.label)}</span>
        <span class="target-tab-meta">${root.entries.length} 个子目录${picked ? ` · 已选 ${picked}` : ''}</span>
      </button>`;
    })
    .join('');
}

function renderTarget() {
  const t = state.target;
  const isBusy = t.scanning || t.trashing;
  renderTargetTabs();

  const root = activeRoot();
  const allEntries = sortedRootEntries(root);
  const entries = filteredRootEntries(root);
  const keyword = t.query.trim();
  const scope = root ? root.scope : t.activeScope;
  const isHomeRoot = !root || root.scope === 'home';

  const searchInput = $('targetSearchInput');
  if (searchInput.value !== t.query) searchInput.value = t.query;
  searchInput.disabled = !root;
  $('targetSearchClear').hidden = !keyword;
  $('targetSearchCount').textContent =
    root && keyword ? `匹配 ${entries.length} / ${allEntries.length} 项` : '';

  $('targetBase').textContent = root ? root.dir : t.baseDir || '—';
  if (!t.scanDone) {
    $('targetMeta').textContent = t.scanning ? '正在扫描用户目录…' : '尚未扫描';
  } else if (!root) {
    $('targetMeta').textContent = '没有可用的扫描根';
  } else {
    $('targetMeta').textContent = `${allEntries.length} 个子目录 · ${
      isHomeRoot ? '已统计大小' : '仅枚举一级目录，未统计大小'
    } · ${formatTime(t.scannedAt)} 更新`;
  }
  $('targetMeta').title = t.mapFile ? `映射文件：${t.mapFile}` : '';

  $('targetScan').textContent = t.scanDone ? '重新扫描' : '开始扫描';
  $('targetScan').disabled = isBusy;
  $('targetOpenBase').disabled = !root;
  const sortable = Boolean(root && isHomeRoot && allEntries.length);
  $('targetSort').disabled = !sortable || isBusy;
  $('targetSort').title = sortable ? '切换主目录排序方式' : '当前根不统计大小，固定按名称排序';
  $('targetSort').textContent = sortable && t.sort === 'size' ? '按大小排序 ↓' : '按名称排序 A→Z';

  const picked = scopeSelection(scope);
  const visibleNames = new Set(entries.map((entry) => entry.name));
  const selected = entries.filter((entry) => picked.has(entry.name));
  const hiddenSelected = [...picked].filter((name) => !visibleNames.has(name)).length;
  const total = selected.reduce((sum, entry) => sum + (entry.size || 0), 0);
  if (isHomeRoot) {
    $('targetSelectedSize').textContent = fmtBytes(total);
    $('targetSelectedCount').textContent = selected.length
      ? `已选 ${selected.length} 个目录${keyword && hiddenSelected ? ` · 另有 ${hiddenSelected} 个非匹配项` : ''}`
      : keyword && hiddenSelected
        ? `当前结果未选择 · 另有 ${hiddenSelected} 个非匹配项已选`
        : '未选择目录';
  } else {
    $('targetSelectedSize').textContent = `${selected.length} 个`;
    $('targetSelectedCount').textContent = selected.length
      ? `已选 · 大小未统计${keyword && hiddenSelected ? ` · 另有 ${hiddenSelected} 个非匹配项` : ''}`
      : keyword && hiddenSelected
        ? `当前结果未选择 · 另有 ${hiddenSelected} 个非匹配项已选`
        : '未选择目录';
  }

  const selectable = entries.filter((entry) => !entry.blocked && entry.advice !== 'avoid');
  $('targetSelectAll').textContent = keyword ? '全选匹配项' : '全选';
  $('targetSelectAll').disabled = !selectable.length || isBusy;
  $('targetTrash').disabled = !selected.length || isBusy;
  $('targetClear').disabled = isBusy || (keyword ? !selected.length : picked.size === 0);

  $('targetProgress').hidden = !isBusy;
  if (isBusy) {
    $('targetBar').style.width = `${Math.max(2, Math.min(100, t.percent))}%`;
    $('targetProgressText').textContent = t.text;
  }

  const list = $('targetList');
  if (!t.roots.length) {
    if (t.scanning) {
      list.innerHTML = '<div class="target-empty">正在读取用户目录并统计大小，目录较多时需要一些时间…</div>';
    } else if (t.scanDone) {
      list.innerHTML = '<div class="target-empty">没有可列出的子目录。</div>';
    } else {
      list.innerHTML = '<div class="target-empty">点击「开始扫描」读取主目录与 AppData 下的子目录。</div>';
    }
    return;
  }
  if (!root) {
    list.innerHTML = '<div class="target-empty">没有可用的扫描根。</div>';
    return;
  }
  if (root.error) {
    list.innerHTML = `<div class="target-empty">${escapeHtml(root.error)}</div>`;
    return;
  }
  if (!entries.length) {
    list.innerHTML = keyword
      ? `<div class="target-empty">没有匹配「${escapeHtml(keyword)}」的目录。<button class="btn ghost small target-empty-btn" data-clear-search>清除搜索</button></div>`
      : '<div class="target-empty">该目录下没有可列出的子目录。</div>';
    return;
  }

  list.innerHTML = entries.map(dirRowHtml).join('');
}

async function scanTargets() {
  const t = state.target;
  if (t.scanning || t.trashing) return;

  const hadScan = t.scanDone;
  t.scanning = true;
  t.percent = 3;
  t.text = '正在读取用户目录…';
  for (const key of Object.keys(t.selected)) t.selected[key] = new Set();
  renderAll();
  setStatus('正在扫描用户目录…', 'busy');

  try {
    const result = await api.targetScan();
    if (result && result.error) throw new Error(result.message || result.error);
    t.baseDir = result.baseDir || t.baseDir;
    t.mapFile = result.mapFile || t.mapFile;
    t.roots = Array.isArray(result.roots) ? result.roots : [];
    if (!t.roots.some((root) => root.scope === t.activeScope)) {
      t.activeScope = t.roots[0] ? t.roots[0].scope : 'home';
    }
    t.scannedAt = result.scannedAt || new Date().toISOString();
    t.scanDone = true;
    const totalDirs = t.roots.reduce((sum, root) => sum + root.entries.length, 0);
    setStatus(`指定清除扫描完成 · 共 ${totalDirs} 个子目录`, 'ok');
  } catch (error) {
    t.scanDone = hadScan;
    setStatus(`指定清除扫描失败：${error.message || error}`, 'warn');
  } finally {
    t.scanning = false;
    t.percent = 100;
    t.text = '';
    renderAll();
  }
}

function toggleTarget(name) {
  const t = state.target;
  if (t.scanning || t.trashing) return;
  const root = activeRoot();
  if (!root) return;
  const entry = root.entries.find((item) => item.name === name);
  if (!entry || entry.blocked || entry.advice === 'avoid') return;
  const picked = scopeSelection(root.scope);
  if (picked.has(name)) picked.delete(name);
  else picked.add(name);
  renderTarget();
}

async function performTrash(scope, names) {
  const t = state.target;
  if (t.scanning || t.trashing || !names.length) return;
  const root = targetRoot(scope);
  const label = root ? root.label : scope;

  t.trashing = true;
  t.percent = 4;
  t.text = `正在移入回收站（${label}）…`;
  $('targetResult').hidden = true;
  $('targetResult').innerHTML = '';
  renderAll();
  setStatus(`正在移入回收站（${label}）…`, 'busy');

  let summary = null;
  try {
    const result = await api.targetTrash(scope, names);
    if (result && result.error) throw new Error(result.message || result.error);
    summary = result;
    const picked = scopeSelection(scope);
    for (const item of summary.trashed || []) picked.delete(item.name);
    renderTargetResult(summary);
    setStatus(
      `已将 ${label} 的 ${summary.moved} 个目录移入回收站${summary.failed ? `，${summary.failed} 个失败` : ''}`,
      summary.failed ? 'warn' : 'ok'
    );
  } catch (error) {
    setStatus(`移入回收站失败：${error.message || error}`, 'warn');
  } finally {
    t.trashing = false;
    t.percent = 100;
    t.text = '';
    renderAll();
  }

  if (summary) {
    // 只从当前根移除已成功处理的条目，其他根的列表与勾选保持不变
    const root = targetRoot(scope);
    if (root) {
      const moved = new Set((summary.trashed || []).map((item) => item.name));
      if (moved.size) root.entries = root.entries.filter((entry) => !moved.has(entry.name));
    }
    renderAll();
  }
}

function renderTargetResult(summary) {
  const rows = (summary.trashed || [])
    .map(
      (item) => `<div class="result-row">
        <div class="result-row-head"><span>${escapeHtml(item.displayName)}</span><strong>${fmtBytes(item.size)}</strong></div>
        <p class="result-note">${escapeHtml(item.name)}</p>
      </div>`
    )
    .join('');

  const failures = summary.failures || [];
  const failBlock = failures.length
    ? `<details class="fail-details" open><summary>${summary.failed} 个目录未能移入回收站</summary><ul>${failures
        .map(
          (failure) =>
            `<li><span class="mono">${escapeHtml(failure.name)}</span><em>${escapeHtml(failure.message)}</em></li>`
        )
        .join('')}</ul></details>`
    : '';

  const label = summary.label || summary.scope || '';
  const html = `<div class="result-head">
      <div><h3>已移入回收站${label ? ` · ${escapeHtml(label)}` : ''}</h3><p class="result-time">${formatTime()} · 共 ${
        summary.moved
      } 个目录</p></div>
      <div class="result-freed"><strong>${fmtBytes(summary.totalSize)}</strong><span>移入回收站</span></div>
    </div>
    <p class="result-note">来源：${escapeHtml(summary.baseDir || label)}。这些目录仍占用回收站空间，清空回收站后才会真正释放磁盘空间；需要找回时可在回收站中还原。</p>
    <div class="result-rows">${rows}</div>
    ${failBlock}`;

  const panel = $('targetResult');
  panel.innerHTML = html;
  panel.hidden = false;
}

/* ------------------------------------------------------------------ 弹窗 */

function closeModal() {
  $('modal').hidden = true;
  pendingAction = '';
  pendingScope = '';
  pendingIds = [];
  pendingNames = [];
}

function openConfirm() {
  const cats = selectedCategories();
  if (!cats.length) return;

  pendingAction = 'clean';
  pendingIds = cats.map((cat) => cat.id);
  pendingNames = [];
  const total = cats.reduce((sum, cat) => sum + cat.size, 0);

  $('modalTitle').textContent = '确认清理';
  $('modalSubtitle').textContent = '清理后这些文件将被永久删除，无法从回收站恢复。';
  $('modalTotalLabel').textContent = '预计释放';
  $('modalConfirm').textContent = '确认清理';
  $('modalList').innerHTML = cats
    .map(
      (cat) => `<li>
        <span class="modal-name">${escapeHtml(cat.name)}</span>
        <span class="modal-size">${fmtBytes(cat.size)}</span>
      </li>`
    )
    .join('');
  $('modalTotal').textContent = fmtBytes(total);

  const notes = [];
  if (!state.isAdmin) {
    const skipped = cats.filter((cat) => cat.requiresAdmin);
    if (skipped.length) {
      notes.push(`以下分类中的系统级目录需要管理员权限，本次会跳过：${skipped.map((cat) => cat.name).join('、')}`);
    }
  }
  if (cats.some((cat) => cat.risk === 'medium' || cat.risk === 'high')) {
    notes.push('回收站中的内容清空后无法恢复，请确认没有需要找回的文件。');
  }

  const note = $('modalNote');
  note.hidden = notes.length === 0;
  note.textContent = notes.join(' ');

  $('modal').hidden = false;
  $('modalConfirm').focus();
}

function openTrashConfirm() {
  const t = state.target;
  const root = activeRoot();
  if (!root) return;
  const picked = scopeSelection(root.scope);
  // 搜索状态下只取过滤后可见的选中项，隐藏项不参与本次清理
  const entries = filteredRootEntries(root).filter((entry) => picked.has(entry.name));
  if (!entries.length) return;

  pendingAction = 'trash';
  pendingScope = root.scope;
  pendingNames = entries.map((entry) => entry.name);
  pendingIds = [];
  const isHomeRoot = root.scope === 'home';

  const total = entries.reduce((sum, entry) => sum + (entry.size || 0), 0);
  $('modalTitle').textContent = `确认移入回收站 · ${root.label}`;
  $('modalSubtitle').textContent = `以下目录位于 ${root.dir}，将整体移入系统回收站，可从回收站还原；清空回收站后才会真正释放磁盘空间。`;
  $('modalTotalLabel').textContent = `共 ${entries.length} 个目录`;
  $('modalConfirm').textContent = '移入回收站';
  $('modalList').innerHTML = entries
    .map(
      (entry) => `<li>
        <span class="modal-name">${escapeHtml(entry.mapped ? entry.displayName : entry.name)}${
          entry.mapped ? `<em class="modal-raw">${escapeHtml(entry.name)}</em>` : ''
        }</span>
        <span class="modal-size">${entry.size === null || entry.size === undefined ? '未统计' : fmtBytes(entry.size)}</span>
      </li>`
    )
    .join('');
  $('modalTotal').textContent = isHomeRoot ? fmtBytes(total) : '未统计';

  const notes = [];
  const caution = entries.filter((entry) => entry.advice === 'caution');
  if (caution.length) {
    const names = caution
      .slice(0, 6)
      .map((entry) => (entry.mapped ? entry.displayName : entry.name))
      .join('、');
    notes.push(
      `包含谨慎删除目录：${names}${caution.length > 6 ? ` 等 ${caution.length} 项` : ''}，删除后可能丢失配置或数据。`
    );
  }
  if (total > 0) {
    notes.push('若目录超过回收站容量上限，系统可能直接删除或拒绝操作，请留意清理结果。');
  }

  const note = $('modalNote');
  note.hidden = notes.length === 0;
  note.textContent = notes.join(' ');
  $('modal').hidden = false;
  $('modalConfirm').focus();
}

/* -------------------------------------------------------------- 交互绑定 */

function bindEvents() {
  document.querySelectorAll('.nav-item').forEach((item) => {
    item.addEventListener('click', () => setMode(item.dataset.mode));
  });

  document.querySelectorAll('.theme-dot').forEach((dot) => {
    dot.addEventListener('click', () => chooseTheme(dot.dataset.theme));
  });

  document.querySelectorAll('.win-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      if (btn.dataset.win === 'min') api.minimize();
      else if (btn.dataset.win === 'max') api.toggleMaximize();
      else api.close();
    });
  });

  $('elevateBtn').addEventListener('click', async () => {
    setStatus('正在请求管理员权限…', 'busy');
    try {
      const result = await api.relaunchAdmin();
      if (!result.ok) setStatus(result.message || '提权失败', 'warn');
    } catch (error) {
      setStatus(`提权失败：${error.message || error}`, 'warn');
    }
  });

  $('simplePrimary').addEventListener('click', () => {
    if (state.cleaning) return;
    if (!state.scanDone) {
      scan();
      return;
    }
    const ids = safeCategories()
      .filter((cat) => cat.size > 0)
      .map((cat) => cat.id);
    if (ids.length) performClean(ids);
  });

  $('simpleRescan').addEventListener('click', () => scan());

  $('advSelectAll').addEventListener('click', () => {
    if (busy()) return;
    const selectable = state.catalog
      .map((meta) => state.categories.get(meta.id))
      .filter((cat) => cat && cat.available);
    const allSelected = selectable.length > 0 && selectable.every((cat) => state.selected.has(cat.id));
    state.selected = allSelected ? new Set() : new Set(selectable.map((cat) => cat.id));
    renderCards();
    renderAdvancedSummary();
  });

  $('advClean').addEventListener('click', openConfirm);

  $('targetScan').addEventListener('click', scanTargets);
  $('targetSort').addEventListener('click', () => {
    if (state.target.scanning || state.target.trashing) return;
    state.target.sort = state.target.sort === 'size' ? 'name' : 'size';
    renderTarget();
  });
  $('targetClear').addEventListener('click', () => {
    const t = state.target;
    const root = activeRoot();
    if (!root) return;
    const picked = scopeSelection(root.scope);
    if (t.query.trim()) {
      // 搜索状态只清空过滤后可见项的勾选
      for (const entry of filteredRootEntries(root)) picked.delete(entry.name);
    } else {
      picked.clear();
    }
    renderTarget();
  });

  $('targetSelectAll').addEventListener('click', () => {
    const t = state.target;
    if (t.scanning || t.trashing) return;
    const root = activeRoot();
    if (!root) return;
    const picked = scopeSelection(root.scope);
    for (const entry of filteredRootEntries(root)) {
      if (!entry.blocked && entry.advice !== 'avoid') picked.add(entry.name);
    }
    renderTarget();
  });

  $('targetSearchInput').addEventListener('input', (event) => {
    state.target.query = event.target.value;
    renderTarget();
  });

  $('targetSearchClear').addEventListener('click', () => {
    state.target.query = '';
    renderTarget();
    $('targetSearchInput').focus();
  });
  $('targetTrash').addEventListener('click', openTrashConfirm);
  $('targetOpenBase').addEventListener('click', () => {
    const root = activeRoot();
    if (!root) return;
    api
      .targetOpenBase(root.scope)
      .then((result) => {
        if (result && !result.ok) setStatus(result.message || '无法打开目录', 'warn');
      })
      .catch(() => setStatus('无法打开目录', 'warn'));
  });

  $('targetTabs').addEventListener('click', (event) => {
    const tab = event.target.closest('.target-tab');
    if (!tab) return;
    if (state.target.scanning || state.target.trashing) return;
    state.target.activeScope = tab.dataset.scope;
    renderTarget();
  });

  $('targetList').addEventListener('click', (event) => {
    if (event.target.closest('[data-clear-search]')) {
      state.target.query = '';
      renderTarget();
      return;
    }
    const row = event.target.closest('.dir-row');
    if (!row) return;
    const name = row.dataset.name;
    const scope = row.dataset.scope || 'home';

    if (event.target.closest('[data-open-dir]')) {
      api
        .targetOpen(scope, name)
        .then((result) => {
          if (result && !result.ok) setStatus(result.message || '无法打开目录', 'warn');
        })
        .catch(() => setStatus('无法打开目录', 'warn'));
      return;
    }

    if (event.target.closest('.cat-check, button')) return;
    if (scope !== state.target.activeScope) return;
    toggleTarget(name);
  });

  $('targetList').addEventListener('change', (event) => {
    const input = event.target.closest('.cat-check');
    if (!input) return;
    const row = input.closest('.dir-row');
    const scope = row ? row.dataset.scope || 'home' : '';
    if (!row || scope !== state.target.activeScope) return;
    const name = row.dataset.name;
    const root = activeRoot();
    if (!root) return;
    const entry = root.entries.find((item) => item.name === name);
    if (!entry || entry.blocked || entry.advice === 'avoid') return;
    const picked = scopeSelection(scope);
    if (input.checked) picked.add(name);
    else picked.delete(name);
    row.classList.toggle('is-selected', input.checked);
    renderTarget();
  });

  $('modalCancel').addEventListener('click', closeModal);
  $('modalVeil').addEventListener('click', closeModal);
  $('modalConfirm').addEventListener('click', () => {
    const action = pendingAction;
    const scope = pendingScope;
    const ids = pendingIds.slice();
    const names = pendingNames.slice();
    closeModal();
    if (action === 'clean' && ids.length) performClean(ids);
    else if (action === 'trash' && scope && names.length) performTrash(scope, names);
  });

  $('topTools').addEventListener('click', (event) => {
    if (event.target.closest('#toolsRescan')) scan();
  });

  $('categories').addEventListener('click', (event) => {
    const card = event.target.closest('.cat');
    if (!card) return;
    const id = card.dataset.id;

    if (event.target.closest('[data-open]')) {
      api.openTarget(id).then((result) => {
        if (result && !result.ok) setStatus(result.message || '无法打开目录', 'warn');
      }).catch(() => setStatus('无法打开目录', 'warn'));
      return;
    }

    if (event.target.closest('.cat-check, .cat-paths, summary, button')) return;
    toggleCategory(id);
  });

  $('categories').addEventListener('change', (event) => {
    const input = event.target.closest('.cat-check');
    if (!input) return;
    const card = input.closest('.cat');
    const id = card.dataset.id;
    if (input.checked) state.selected.add(id);
    else state.selected.delete(id);
    card.classList.toggle('is-selected', input.checked);
    renderAdvancedSummary();
  });

  document.addEventListener('keydown', (event) => {
    if (event.key === 'Escape' && !$('modal').hidden) closeModal();
  });

  api.onWindowState((windowState) => {
    $('app').classList.toggle('is-maximized', Boolean(windowState.maximized));
  });

  api.onScanProgress((event) => {
    if (event.phase === 'start') {
      state.scanPercent = event.total ? (event.index / event.total) * 100 : 5;
      state.scanText = `正在扫描：${event.name}（${event.index + 1}/${event.total}）`;
      setStatus(`正在扫描：${event.name}`, 'busy');
    } else if (event.phase === 'done') {
      state.scanPercent = event.total ? ((event.index + 1) / event.total) * 100 : 100;
      state.scanText = `已完成：${event.name || (event.category && event.category.name) || ''}`;
      if (event.category) {
        state.categories.set(event.category.id, event.category);
        renderSimple();
        renderCards();
      }
    }
    renderProgress();
  });

  api.onCleanProgress((event) => {
    if (event.phase === 'start') {
      state.cleanPercent = event.total ? (event.index / event.total) * 100 : 5;
      state.cleanText = `正在清理：${event.name}（${event.index + 1}/${event.total}）`;
      setStatus(`正在清理：${event.name}`, 'busy');
    } else if (event.phase === 'done') {
      state.cleanPercent = event.total ? ((event.index + 1) / event.total) * 100 : 100;
      state.cleanText = `已完成：${event.report ? event.report.name : ''}`;
    }
    renderProgress();
  });

  api.onTargetProgress((event) => {
    const target = state.target;
    const scopeCount = Number(event.scopeCount) || 4;
    const scopeIndex = Number(event.scopeIndex) || 0;
    if (event.phase === 'trash') {
      target.percent = event.total ? (event.index / event.total) * 100 : 100;
      const label = event.label ? `${event.label} · ` : '';
      target.text = `正在移入回收站 · ${label}${event.name}（${event.index}/${event.total}）`;
      setStatus(`正在移入回收站：${event.name}`, 'busy');
    } else if (event.phase === 'scope-start') {
      target.percent = (scopeIndex / scopeCount) * 100 + 1;
      target.text =
        event.scope === 'home'
          ? `正在统计主目录 ${event.total} 个目录的大小…`
          : `正在读取 ${event.label || 'AppData'} 下 ${event.total} 个子目录…`;
    } else if (event.phase === 'done') {
      const local = event.total ? event.index / event.total : 1;
      target.percent = ((scopeIndex + local) / scopeCount) * 100;
      target.text = `${event.label || ''} 已识别 ${event.index}/${event.total}：${event.name}`;
    }
    if (state.mode === 'target') renderTarget();
  });
}

function toggleCategory(id) {
  if (busy()) return;
  const cat = state.categories.get(id);
  if (!cat || !cat.available) return;
  if (state.selected.has(id)) state.selected.delete(id);
  else state.selected.add(id);
  renderCards();
  renderAdvancedSummary();
}

/* ------------------------------------------------------------------ 启动 */

async function init() {
  bindEvents();
  renderCards();

  try {
    const [info, catalog] = await Promise.all([api.info(), api.catalog()]);
    state.isAdmin = Boolean(info.isAdmin);
    state.version = info.version || '0.1.0';
    state.catalog = Array.isArray(catalog) ? catalog : [];
    state.target.baseDir = info.homeDir || '';
    applyTheme(info.theme || 'midnight');
    $('versionLabel').textContent = `v${state.version}`;
    updateAdminUI();
    renderAll();
    setStatus('就绪', 'ok');
    scan();
  } catch (error) {
    setStatus(`初始化失败：${error.message || error}`, 'warn');
  }
}

init();
