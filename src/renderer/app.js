'use strict';

const dom = {
  app: document.getElementById('app'),
  grid: document.getElementById('grid'),
  content: document.getElementById('content'),
  tip: document.getElementById('tileTip'),
  tipName: document.getElementById('tileTipName'),
  tipPath: document.getElementById('tileTipPath'),
  empty: document.getElementById('empty'),
  emptyTitle: document.getElementById('emptyTitle'),
  emptyText: document.getElementById('emptyText'),
  emptyActions: document.getElementById('emptyActions'),
  settings: document.getElementById('settings'),
  viewTitle: document.getElementById('viewTitle'),
  viewSubtitle: document.getElementById('viewSubtitle'),
  countAll: document.getElementById('countAll'),
  search: document.getElementById('search'),
  statusText: document.getElementById('statusText'),
  statusDot: document.getElementById('statusDot'),
  version: document.getElementById('version'),
  dataPath: document.getElementById('dataPath'),
  aboutVersion: document.getElementById('aboutVersion'),
  aboutRuntime: document.getElementById('aboutRuntime'),
  aboutData: document.getElementById('aboutData'),
  missingBanner: document.getElementById('missingBanner'),
  missingText: document.getElementById('missingText'),
  themeDots: document.getElementById('themeDots'),
  themeGrid: document.getElementById('themeGrid'),
  iconGrid: document.getElementById('iconGrid'),
  autoStartToggle: document.getElementById('autoStartToggle'),
  brandIcon: document.getElementById('brandIcon'),
  brandGlyph: document.getElementById('brandGlyph')
};

const state = {
  apps: [],
  view: 'all',
  query: '',
  theme: 'midnight',
  icon: 'icon-01',
  icons: [],
  autoStart: false,
  info: null
};

const VIEW_META = {
  all: { title: '全部应用', sub: (count) => `${count} 个程序` },
  favorites: { title: '收藏', sub: (count) => `${count} 个收藏` },
  recent: { title: '最近使用', sub: (count) => `${count} 条启动记录` },
  settings: { title: '设置', sub: () => '主题与数据' }
};

const EMPTY_COPY = {
  all: {
    title: '还没有添加任何软件',
    text: '把常用的程序收进同一个地方。拖入程序文件夹或 .exe 文件，或点击下方按钮开始导入。',
    actions: true
  },
  favorites: {
    title: '还没有收藏的软件',
    text: '在应用卡片上点击星标，就能把常用的程序固定在这里。',
    actions: false
  },
  recent: {
    title: '还没有启动记录',
    text: '从启动器打开过的程序会出现在这里，方便再次唤起。',
    actions: false
  }
};

let statusTimer = null;

/* --------------------------------------------------------------- 状态栏 */

function setStatus(text, warn = false) {
  dom.statusText.textContent = text;
  dom.statusDot.classList.toggle('is-warn', warn);
  clearTimeout(statusTimer);
  if (text !== '就绪') {
    statusTimer = setTimeout(() => {
      dom.statusText.textContent = '就绪';
      dom.statusDot.classList.remove('is-warn');
    }, 3200);
  }
}

/* ----------------------------------------------------------------- 主题 */

function applyTheme(theme) {
  state.theme = theme;
  document.documentElement.dataset.theme = theme;

  for (const dot of dom.themeDots.querySelectorAll('.theme-dot')) {
    dot.classList.toggle('is-active', dot.dataset.theme === theme);
  }
  for (const card of dom.themeGrid.querySelectorAll('.theme-card')) {
    card.classList.toggle('is-active', card.dataset.theme === theme);
  }
}

async function switchTheme(theme) {
  applyTheme(theme);
  await window.qingyan.setTheme(theme);
}

/* ---------------------------------------------------------------- 主图标 */

function renderIconChoices() {
  dom.iconGrid.replaceChildren();

  for (const item of state.icons) {
    const button = document.createElement('button');
    button.className = 'icon-choice';
    button.type = 'button';
    button.dataset.icon = item.id;

    if (item.thumb) {
      const image = document.createElement('img');
      image.src = item.thumb;
      image.alt = '';
      image.draggable = false;
      button.append(image);
    }

    const label = document.createElement('span');
    label.textContent = item.id.replace('icon-', '#');
    button.append(label);

    button.addEventListener('click', () => chooseIcon(item.id));
    dom.iconGrid.append(button);
  }
}

function applyIcon(icon) {
  state.icon = icon;
  const current = state.icons.find((item) => item.id === icon);
  const thumb = current?.thumb || null;

  // 注意：brandGlyph 是 <svg>，svg 元素没有 hidden 属性，
  // 必须操作 attribute（配合 CSS 的 [hidden] 规则），否则旧图标不会消失
  if (thumb) dom.brandIcon.src = thumb;
  dom.brandIcon.toggleAttribute('hidden', !thumb);
  dom.brandGlyph.toggleAttribute('hidden', Boolean(thumb));

  for (const button of dom.iconGrid.querySelectorAll('.icon-choice')) {
    button.classList.toggle('is-active', button.dataset.icon === icon);
  }
}

async function chooseIcon(icon) {
  const settings = await window.qingyan.setAppIcon(icon);
  applyIcon(settings.icon);
  setStatus(`主图标已切换为 ${icon.replace('icon-', '#')}`);
}

/* -------------------------------------------------------------- 开机启动 */

function applyAutoStart(enabled) {
  state.autoStart = Boolean(enabled);
  const toggle = dom.autoStartToggle;
  if (!toggle) return;
  toggle.setAttribute('aria-checked', state.autoStart ? 'true' : 'false');
}

async function toggleAutoStart() {
  const next = !state.autoStart;
  const toggle = dom.autoStartToggle;
  if (toggle) toggle.disabled = true;
  try {
    const result = await window.qingyan.setAutoStart(next);
    applyAutoStart(result.autoStart);
    if (result.ok) {
      setStatus(result.autoStart ? '已开启开机启动，登录后驻留托盘' : '已关闭开机启动');
    } else {
      setStatus(`设置失败：${result.message || '写入注册表被拒绝'}`, true);
    }
  } catch (error) {
    setStatus(`设置失败：${error.message}`, true);
  } finally {
    if (toggle) toggle.disabled = false;
  }
}

function bindAutoStart() {
  if (!dom.autoStartToggle) return;
  dom.autoStartToggle.addEventListener('click', toggleAutoStart);
}

/* --------------------------------------------------------------- 渲染层 */

function visibleApps() {
  let list = state.apps;

  if (state.view === 'favorites') list = list.filter((item) => item.favorite);
  if (state.view === 'recent') {
    list = list
      .filter((item) => item.lastLaunchedAt)
      .sort((a, b) => String(b.lastLaunchedAt).localeCompare(String(a.lastLaunchedAt)))
      .slice(0, 18);
  }

  const query = state.query.trim().toLowerCase();
  if (query) {
    list = list.filter(
      (item) => item.name.toLowerCase().includes(query) || item.path.toLowerCase().includes(query)
    );
  }

  return list;
}

function render() {
  const meta = VIEW_META[state.view];
  const isSettings = state.view === 'settings';

  dom.viewTitle.textContent = meta.title;
  dom.countAll.textContent = String(state.apps.length);

  for (const navItem of document.querySelectorAll('.nav-item')) {
    navItem.classList.toggle('is-active', navItem.dataset.view === state.view);
  }

  dom.settings.hidden = !isSettings;
  dom.empty.hidden = isSettings;

  if (isSettings) {
    dom.grid.hidden = true;
    dom.missingBanner.hidden = true;
    dom.viewSubtitle.textContent = meta.sub();
    renderSettings();
    return;
  }

  const list = visibleApps();
  dom.viewSubtitle.textContent = meta.sub(list.length);
  dom.grid.hidden = list.length === 0;
  dom.empty.hidden = list.length > 0;

  renderTiles(list);
  renderEmpty(list.length);
  renderMissingBanner();
}

function renderMissingBanner() {
  const missing = state.apps.filter((item) => item.missing);
  if (!missing.length) {
    dom.missingBanner.hidden = true;
    return;
  }
  dom.missingText.textContent = `有 ${missing.length} 个程序的源文件路径已失效，无法启动。`;
  dom.missingBanner.hidden = false;
}

function renderEmpty(visibleCount) {
  if (visibleCount > 0) return;

  const query = state.query.trim();

  if (query) {
    dom.emptyTitle.textContent = '没有找到匹配的软件';
    dom.emptyText.textContent = `没有与“${query}”匹配的结果，换个关键词再试试。`;
    dom.emptyActions.hidden = true;
    return;
  }

  const copy = EMPTY_COPY[state.view] || EMPTY_COPY.all;
  dom.emptyTitle.textContent = copy.title;
  dom.emptyText.textContent = copy.text;
  dom.emptyActions.hidden = !copy.actions;
}

function iconButton(label, svgPath, onClick, extraClass = '') {
  const button = document.createElement('button');
  button.className = `icon-btn ${extraClass}`.trim();
  button.type = 'button';
  button.title = label;
  button.innerHTML = `<svg viewBox="0 0 24 24" fill="none">${svgPath}</svg>`;
  button.addEventListener('click', (event) => {
    event.stopPropagation();
    onClick();
  });
  return button;
}

const STAR_PATH =
  '<path d="M12 4.8l2.1 4.4 4.8.7-3.5 3.4.85 4.8L12 15.85 7.75 18.1l.85-4.8L5.1 9.9l4.8-.7L12 4.8z" stroke="currentColor" stroke-width="1.5" stroke-linejoin="round" />';
const FOLDER_PATH =
  '<path d="M4 8.2a2 2 0 012-2h3l1.8 2H18a2 2 0 012 2v6.6a2 2 0 01-2 2H6a2 2 0 01-2-2V8.2z" stroke="currentColor" stroke-width="1.5" stroke-linejoin="round" />';
const GEAR_PATH =
  '<path d="M12 15.2a3.2 3.2 0 100-6.4 3.2 3.2 0 000 6.4z" stroke="currentColor" stroke-width="1.5" /><path d="M19 12.6c0-.2.05-.4.05-.6s0-.4-.05-.6l1.5-1.1-1.4-2.5-1.8.6c-.3-.24-.66-.44-1.02-.6L15.9 6h-2.9l-.4 1.8c-.36.16-.72.36-1.02.6l-1.8-.6-1.4 2.5L9.9 11.4c0 .2-.05.4-.05.6s0 .4.05.6l-1.5 1.1 1.4 2.5 1.8-.6c.3.24.66.44 1.02.6l.4 1.8h2.9l.38-1.8c.36-.16.72-.36 1.02-.6l1.8.6 1.4-2.5-1.5-1.1z" stroke="currentColor" stroke-width="1.2" stroke-linejoin="round" />';
const TRASH_PATH =
  '<path d="M6.5 8h11M10 8V6.4c0-.5.4-.9.9-.9h2.2c.5 0 .9.4.9.9V8M8.4 8l.6 9.1c0 .6.5 1 1.1 1h3.8c.6 0 1-.4 1.1-1L16.6 8" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" />';

/* -------------------------------------------------------- 卡片悬停提示 */

let tipTimer = null;

function hideTileTip() {
  clearTimeout(tipTimer);
  dom.tip.classList.remove('is-visible');
  dom.tip.setAttribute('aria-hidden', 'true');
}

function showTileTip(tile, item) {
  clearTimeout(tipTimer);

  dom.tipName.textContent = item.name || '未命名程序';
  dom.tipPath.textContent = item.path;
  dom.tipPath.classList.toggle('is-missing', Boolean(item.missing));

  // 先按内容量出尺寸，再贴到卡片上方；上方空间不够时翻到下方
  const tipRect = dom.tip.getBoundingClientRect();
  const tileRect = tile.getBoundingClientRect();
  const gap = 8;
  const edge = 8;

  let top = tileRect.top - tipRect.height - gap;
  if (top < edge) top = tileRect.bottom + gap;

  let left = Math.min(tileRect.left, window.innerWidth - tipRect.width - edge);
  left = Math.max(edge, left);

  dom.tip.style.left = `${Math.round(left)}px`;
  dom.tip.style.top = `${Math.round(top)}px`;
  dom.tip.classList.add('is-visible');
  dom.tip.setAttribute('aria-hidden', 'false');
}

function scheduleTileTip(tile, item) {
  // 拖动排序期间不弹提示，避免跟着指针到处闪
  if (dragState && dragState.active) return;
  clearTimeout(tipTimer);
  tipTimer = setTimeout(() => showTileTip(tile, item), 260);
}

/* ------------------------------------------------------------ 拖动排序 */

const DRAG_THRESHOLD = 6;
const CLICK_SUPPRESS_MS = 320;

let dragState = null;
let lastDragEndAt = 0;

function canReorder() {
  // 只在“全部应用”且没有搜索过滤时排序，避免把局部顺序写回全量数据
  return state.view === 'all' && !state.query.trim();
}

function shouldSuppressClick() {
  return Date.now() - lastDragEndAt < CLICK_SUPPRESS_MS;
}

function beginReorder(event, tile, item) {
  if (event.button !== 0) return;
  if (event.pointerType && event.pointerType !== 'mouse') return;
  if (!canReorder()) return;
  if (event.target.closest('.tile-actions')) return;
  if (event.target.closest('.tile-tool-btn')) return;
  if (dragState) return;

  hideTileTip();
  const originalIndex = state.apps.findIndex((app) => app.id === item.id);
  dragState = {
    pointerId: event.pointerId,
    startX: event.clientX,
    startY: event.clientY,
    tile,
    item,
    active: false,
    ghost: null,
    placeholder: null,
    originalIndex,
    index: originalIndex
  };

  window.addEventListener('pointermove', onReorderMove);
  window.addEventListener('pointerup', endReorder);
  window.addEventListener('pointercancel', cancelReorder);
  window.addEventListener('blur', cancelReorder);
  window.addEventListener('keydown', onReorderKeyDown);
}

function startReorderVisuals() {
  const { tile } = dragState;
  // 入场动画还在跑时先定格，避免测量到偏移中的位置
  tile.style.animation = 'none';
  const rect = tile.getBoundingClientRect();

  const ghost = tile.cloneNode(true);
  ghost.classList.add('is-drag-ghost');
  ghost.setAttribute('aria-hidden', 'true');
  ghost.style.left = `${rect.left}px`;
  ghost.style.top = `${rect.top}px`;
  ghost.style.width = `${rect.width}px`;
  ghost.style.height = `${rect.height}px`;
  document.body.append(ghost);

  const placeholder = document.createElement('div');
  placeholder.className = 'tile-placeholder';
  placeholder.style.height = `${rect.height}px`;

  tile.classList.add('is-drag-origin');
  tile.parentElement.insertBefore(placeholder, tile.nextSibling);
  dom.app.classList.add('is-reordering');

  dragState.active = true;
  dragState.ghost = ghost;
  dragState.placeholder = placeholder;
}

function onReorderMove(event) {
  if (!dragState || event.pointerId !== dragState.pointerId) return;

  const dx = event.clientX - dragState.startX;
  const dy = event.clientY - dragState.startY;

  if (!dragState.active) {
    if (Math.hypot(dx, dy) < DRAG_THRESHOLD) return;
    startReorderVisuals();
  }

  dragState.ghost.style.transform = `translate(${dx}px, ${dy}px) scale(1.03) rotate(0.8deg)`;
  autoScrollWhileDragging(event.clientY);
  updateDropTarget(event.clientX, event.clientY);
}

function autoScrollWhileDragging(clientY) {
  const rect = dom.content.getBoundingClientRect();
  const edge = 56;
  const step = 16;
  if (clientY < rect.top + edge) dom.content.scrollTop -= step;
  else if (clientY > rect.bottom - edge) dom.content.scrollTop += step;
}

function updateDropTarget(clientX, clientY) {
  const { placeholder } = dragState;
  const others = Array.from(dom.grid.querySelectorAll('.tile:not(.is-drag-origin)'));

  let target = others.length;
  for (let i = 0; i < others.length; i += 1) {
    const rect = others[i].getBoundingClientRect();
    if (clientY < rect.top) {
      target = i;
      break;
    }
    if (clientY <= rect.bottom && clientX < rect.left + rect.width / 2) {
      target = i;
      break;
    }
  }

  dragState.index = target;

  if (target < others.length) {
    const reference = others[target];
    if (placeholder.nextElementSibling !== reference) {
      dom.grid.insertBefore(placeholder, reference);
    }
  } else if (dom.grid.lastElementChild !== placeholder) {
    dom.grid.append(placeholder);
  }
}

function onReorderKeyDown(event) {
  if (event.key === 'Escape') {
    event.preventDefault();
    cancelReorder();
  }
}

function endReorder(event) {
  if (!dragState) return;
  if (event && event.pointerId !== undefined && event.pointerId !== dragState.pointerId) return;

  const current = dragState;

  if (current.active) {
    const { tile, placeholder, ghost, item, index, originalIndex } = current;

    ghost.remove();
    if (placeholder.parentNode) {
      // 把原卡片放回占位处，界面直接呈现落位结果，不重放整屏入场动画
      placeholder.parentNode.insertBefore(tile, placeholder);
      placeholder.remove();
    }
    tile.classList.remove('is-drag-origin');
    dom.app.classList.remove('is-reordering');
    lastDragEndAt = Date.now();

    if (index === originalIndex) {
      cleanupReorder();
      return;
    }

    const ordered = state.apps.filter((app) => app.id !== item.id);
    const insertAt = Math.max(0, Math.min(index, ordered.length));
    ordered.splice(insertAt, 0, item);
    state.apps = ordered;

    const ids = ordered.map((app) => app.id);
    window.qingyan
      .reorder(ids)
      .then((apps) => {
        // 主进程按新顺序回读；若失败保持本地顺序即可，下次刷新会重新对齐
        if (Array.isArray(apps) && apps.length) state.apps = apps;
      })
      .catch(() => {
        setStatus('排序保存失败', true);
        refresh();
      });
  }

  cleanupReorder();
}

function cancelReorder() {
  if (!dragState) return;

  if (dragState.active) {
    dragState.ghost?.remove();
    dragState.placeholder?.remove();
    dragState.tile.classList.remove('is-drag-origin');
    dom.app.classList.remove('is-reordering');
    lastDragEndAt = Date.now();
  }

  cleanupReorder();
}

function cleanupReorder() {
  window.removeEventListener('pointermove', onReorderMove);
  window.removeEventListener('pointerup', endReorder);
  window.removeEventListener('pointercancel', cancelReorder);
  window.removeEventListener('blur', cancelReorder);
  window.removeEventListener('keydown', onReorderKeyDown);
  dragState = null;
}

/* ------------------------------------------------------- 内存清理快捷清理 */

// 内置工具目录名固定为 MemClean，用它识别「内存清理」卡片
const MEMCLEAN_DIR_RE = /[\\/]MemClean$/i;

let memCleanBusy = false;

function isMemCleanItem(item) {
  return MEMCLEAN_DIR_RE.test(String(item.path || ''));
}

function formatBytes(value) {
  let number = Math.abs(Number(value) || 0);
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let index = 0;
  while (number >= 1024 && index < units.length - 1) {
    number /= 1024;
    index += 1;
  }
  const text = index <= 1 ? String(Math.round(number)) : number < 10 ? number.toFixed(2) : number.toFixed(1);
  return `${text} ${units[index]}`;
}

// 卡片本身 = 静默清理一次（不打开界面），结果写回卡片与状态栏
async function runMemClean(item, tile) {
  if (memCleanBusy) return;
  if (item.missing) {
    setStatus('工具目录不存在，无法执行清理', true);
    return;
  }

  memCleanBusy = true;
  hideTileTip();
  tile.classList.add('is-busy');

  const note = tile.querySelector('.tile-path');
  const previousNote = note ? note.textContent : '';
  if (note) note.textContent = '正在清理运行内存…';
  setStatus('正在清理运行内存…');

  try {
    const response = await window.qingyan.memClean();
    if (!response || !response.ok) {
      setStatus(response?.message || '内存清理失败', true);
      if (note) note.textContent = '清理失败，可再次点击重试';
      return;
    }

    const data = response.result || {};
    const counts = data.counts || {};
    const depthText = data.depth === 'deep' ? '深度' : '轻度';
    const delta = Number(data.delta) || 0;
    const partial = Number(counts.partial) || 0;
    const skipped = Number(counts.skipped) || 0;
    const failed = Number(counts.failed) || 0;

    let message =
      delta > 0
        ? `${depthText}清理完成 · 释放 ${formatBytes(delta)}`
        : `${depthText}清理完成 · 可用内存无明显变化`;
    if (partial) message += ` · 部分完成 ${partial} 项`;
    if (skipped) message += ` · 跳过 ${skipped} 项`;
    if (failed) message += ` · 失败 ${failed} 项`;
    setStatus(message, Boolean(partial || skipped || failed));

    if (note) {
      note.textContent =
        delta > 0
          ? `上次${depthText}清理 · 释放 ${formatBytes(delta)}`
          : `上次${depthText}清理 · 无明显变化`;
    }
  } catch (error) {
    setStatus(`内存清理失败：${error?.message || error}`, true);
    if (note) note.textContent = previousNote || '清理失败，可再次点击重试';
  } finally {
    tile.classList.remove('is-busy');
    memCleanBusy = false;
  }
}

function renderTiles(list) {
  if (dragState) cancelReorder();
  hideTileTip();
  dom.grid.replaceChildren();

  list.forEach((item, index) => {
    const tile = document.createElement('article');
    tile.className = 'tile';
    tile.style.animationDelay = `${Math.min(index * 22, 180)}ms`;
    if (item.favorite) tile.classList.add('is-favorite');
    if (item.missing) tile.classList.add('is-missing');

    const icon = document.createElement(item.icon ? 'img' : 'div');
    icon.className = 'tile-icon';
    if (item.icon) {
      icon.src = item.icon;
      icon.alt = '';
      icon.draggable = false;
    } else {
      icon.textContent = item.name.slice(0, 1).toUpperCase();
      icon.style.display = 'grid';
      icon.style.placeItems = 'center';
      icon.style.fontSize = '18px';
      icon.style.fontWeight = '600';
      icon.style.color = 'rgba(255,255,255,0.72)';
    }

    const meta = document.createElement('div');
    meta.className = 'tile-meta';

    const name = document.createElement('div');
    name.className = 'tile-name';
    name.textContent = item.name;

    const sub = document.createElement('div');
    sub.className = 'tile-path';
    if (item.missing) {
      sub.classList.add('is-missing');
      sub.textContent = '路径已失效';
    } else {
      sub.textContent = item.note || item.path;
    }

    meta.append(name, sub);

    const actions = document.createElement('div');
    actions.className = 'tile-actions';
    actions.append(
      iconButton(item.favorite ? '取消收藏' : '收藏', STAR_PATH, () => toggleFavorite(item.id), 'favorite-btn'),
      iconButton('打开所在文件夹', FOLDER_PATH, () => window.qingyan.reveal(item.id)),
      iconButton('打开程序数据目录', GEAR_PATH, () => window.qingyan.openAppDir(item.id)),
      iconButton('移除映射', TRASH_PATH, () => removeApp(item.id))
    );

    tile.append(icon, meta, actions);

    // 内存清理卡片：图标右侧提供「打开工具」，卡片本身则执行静默清理
    if (isMemCleanItem(item)) {
      const toolButton = document.createElement('button');
      toolButton.className = 'tile-tool-btn';
      toolButton.type = 'button';
      toolButton.title = '打开内存清理完整界面';
      toolButton.textContent = '打开工具';
      toolButton.addEventListener('click', (event) => {
        event.stopPropagation();
        launchApp(item);
      });
      tile.append(toolButton);
    }

    tile.addEventListener('click', (event) => {
      // 刚结束拖动时不触发打开，避免松手误启动
      if (shouldSuppressClick()) {
        event.preventDefault();
        event.stopPropagation();
        return;
      }
      hideTileTip();
      if (isMemCleanItem(item)) runMemClean(item, tile);
      else launchApp(item);
    });

    tile.addEventListener('pointerdown', (event) => beginReorder(event, tile, item));

    // 卡片提示：名称 + 完整路径；操作条里的按钮有自己的提示，不重复弹出
    tile.addEventListener('mouseenter', () => scheduleTileTip(tile, item));
    tile.addEventListener('mouseleave', hideTileTip);
    actions.addEventListener('mouseenter', hideTileTip);
    actions.addEventListener('mouseleave', () => scheduleTileTip(tile, item));

    dom.grid.append(tile);
  });
}

function renderSettings() {
  if (!state.info) return;
  dom.aboutVersion.textContent = `v${state.info.version}`;
  dom.aboutRuntime.textContent = runtimeLabel(state.info);
  dom.aboutData.textContent = state.info.appsDir;
}

function runtimeLabel(info) {
  const runtime = info.runtime || (info.electron ? `Electron ${info.electron}` : '');
  return `${runtime} · ${info.platform}`;
}

/* ----------------------------------------------------------------- 动作 */

async function refresh() {
  state.apps = await window.qingyan.list();
  render();
}

async function addPrograms() {
  const result = await window.qingyan.add();
  state.apps = result.apps || [];
  render();
  if (result.added > 0) setStatus(`已导入 ${result.added} 个程序映射`);
}

async function launchApp(item) {
  if (item.missing) {
    setStatus('源文件路径已失效，请移除后重新导入', true);
    return;
  }
  const result = await window.qingyan.launch(item.id);
  if (!result.ok) {
    setStatus(result.message || '启动失败', true);
    return;
  }
  setStatus(`正在启动 ${item.name}`);
  state.apps = await window.qingyan.list();
  render();
}

async function toggleFavorite(id) {
  state.apps = await window.qingyan.favorite(id);
  render();
}

async function removeApp(id) {
  state.apps = await window.qingyan.remove(id);
  render();
  setStatus('已移除该程序映射');
}

/* --------------------------------------------------------------- 事件绑定 */

function bindWindowControls() {
  for (const button of document.querySelectorAll('[data-win]')) {
    button.addEventListener('click', () => {
      const action = button.dataset.win;
      if (action === 'close') window.qingyan.close();
      else if (action === 'min') window.qingyan.minimize();
      else if (action === 'max') window.qingyan.toggleMaximize();
    });
  }

  window.qingyan.onWindowState(({ maximized }) => {
    dom.app.classList.toggle('is-maximized', Boolean(maximized));
  });
}

// 无边框窗口：条状区域按下时交给宿主走系统拖动，双击切换最大化
function bindWindowDrag() {
  const zones = [document.querySelector('.topbar'), document.querySelector('.brand')].filter(Boolean);
  const interactive = 'button, input, kbd, a, .tools, .win-controls, .nav, .search';

  for (const zone of zones) {
    zone.addEventListener('pointerdown', (event) => {
      if (event.button !== 0) return;
      if (event.target.closest(interactive)) return;
      window.qingyan.beginWindowDrag();
    });

    zone.addEventListener('dblclick', (event) => {
      if (event.target.closest(interactive)) return;
      window.qingyan.toggleMaximize();
    });
  }
}

function bindNavigation() {
  for (const navItem of document.querySelectorAll('.nav-item')) {
    navItem.addEventListener('click', () => {
      state.view = navItem.dataset.view;
      render();
    });
  }
}

function bindTheme() {
  for (const dot of dom.themeDots.querySelectorAll('.theme-dot')) {
    dot.addEventListener('click', () => switchTheme(dot.dataset.theme));
  }
  for (const card of dom.themeGrid.querySelectorAll('.theme-card')) {
    card.addEventListener('click', () => switchTheme(card.dataset.theme));
  }
}

function bindSearch() {
  dom.search.addEventListener('input', () => {
    state.query = dom.search.value;
    render();
  });

  document.addEventListener('keydown', (event) => {
    if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 'k') {
      event.preventDefault();
      dom.search.focus();
      dom.search.select();
      return;
    }
    if (event.key === 'Escape' && document.activeElement === dom.search) {
      dom.search.value = '';
      state.query = '';
      dom.search.blur();
      render();
    }
  });
}

function bindTooltip() {
  // 卡片位置会随滚动、缩放变化，出现这些操作时直接收起提示
  dom.content.addEventListener('scroll', hideTileTip, { passive: true });
  window.addEventListener('resize', hideTileTip);
  window.addEventListener('blur', hideTileTip);
}

function bindActions() {
  for (const button of [document.getElementById('addBtn'), document.getElementById('emptyAdd')]) {
    button.addEventListener('click', addPrograms);
  }

  for (const button of [document.getElementById('openData'), document.getElementById('openData2')]) {
    button.addEventListener('click', () => window.qingyan.openDataDir());
  }

  document.getElementById('cleanMissing').addEventListener('click', async () => {
    state.apps = await window.qingyan.removeMissing();
    render();
    setStatus('已移除失效条目');
  });

  document.getElementById('clearAll').addEventListener('click', async () => {
    // 清空是不可撤销的：只删条目映射与图标，不影响原始程序文件
    const confirmed = window.confirm(
      '清空后所有程序映射都会被移除（原始程序文件不受影响）。确定继续？'
    );
    if (!confirmed) return;
    try {
      state.apps = await window.qingyan.clearAll();
      render();
      setStatus('已清空全部条目');
    } catch (error) {
      setStatus(`清空失败：${error.message}`, true);
    }
  });
}

function bindDragAndDrop() {
  // WebView2 宿主用原生 CDropTarget 接管拖放：路径由主进程提供，页面只负责视觉反馈
  if (typeof window.qingyan.onDrop === 'function') {
    window.qingyan.onDragState((dragStateValue) => {
      dom.app.classList.toggle('is-dragover', dragStateValue === 'enter');
    });

    window.qingyan.onDrop(async (paths) => {
      dom.app.classList.remove('is-dragover');
      if (!paths.length) return;
      const result = await window.qingyan.addPaths(paths);
      state.apps = result.apps || [];
      render();
      setStatus(
        result.added > 0 ? `已导入 ${result.added} 个程序映射` : '没有新增程序（可能已存在或格式不支持）',
        result.added === 0
      );
    });
    return;
  }

  let depth = 0;

  window.addEventListener('dragenter', (event) => {
    event.preventDefault();
    depth += 1;
    dom.app.classList.add('is-dragover');
  });

  window.addEventListener('dragover', (event) => {
    event.preventDefault();
    if (event.dataTransfer) event.dataTransfer.dropEffect = 'copy';
  });

  window.addEventListener('dragleave', (event) => {
    event.preventDefault();
    depth = Math.max(0, depth - 1);
    if (depth === 0) dom.app.classList.remove('is-dragover');
  });

  window.addEventListener('drop', async (event) => {
    event.preventDefault();
    depth = 0;
    dom.app.classList.remove('is-dragover');

    const files = Array.from(event.dataTransfer?.files || []);
    const paths = files.map((file) => window.qingyan.pathForFile(file)).filter(Boolean);
    if (!paths.length) return;

    try {
      const result = await window.qingyan.addPaths(paths);
      state.apps = result.apps || [];
      render();
      setStatus(
        result.added > 0 ? `已导入 ${result.added} 个程序映射` : '没有新增程序（可能已存在或格式不支持）',
        result.added === 0
      );
    } catch (error) {
      setStatus(`导入失败：${error.message}`, true);
    }
  });
}

/* ------------------------------------------------------------------ 启动 */

async function init() {
  bindWindowControls();
  bindWindowDrag();
  bindNavigation();
  bindTheme();
  bindSearch();
  bindTooltip();
  bindActions();
  bindDragAndDrop();
  bindAutoStart();

  // 任何一步失败都不该留下半截骨架屏：统一兜住并给出可读提示
  try {
    const [info, settings, icons] = await Promise.all([
      window.qingyan.info(),
      window.qingyan.settings(),
      window.qingyan.icons()
    ]);
    state.info = info;
    state.icons = Array.isArray(icons) ? icons : [];

    dom.version.textContent = `v${info.version}`;
    dom.dataPath.textContent = info.appsDir;
    dom.aboutVersion.textContent = `v${info.version}`;
    dom.aboutRuntime.textContent = runtimeLabel(info);
    dom.aboutData.textContent = info.appsDir;

    applyTheme(settings.theme);
    renderIconChoices();
    applyIcon(settings.icon);
    applyAutoStart(settings.autoStart);
    await refresh();
  } catch (error) {
    setStatus(`初始化失败：${error.message}`, true);
  }
}

init();
