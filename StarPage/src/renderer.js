/* ==========================================================================
   星页 — 渲染进程逻辑
   多笔记 / 侧边栏 / 自动保存 / 搜索 / 字数统计 / Markdown 预览 / 主题切换
   ========================================================================== */

(function () {
  'use strict'

  var api = window.api
  var $ = function (sel) { return document.querySelector(sel) }

  /* 主题定义：id 同时作为 CSS 变量选择器 [data-theme=id] 与主进程外观标识 */
  var THEMES = [
    { id: 'dark',  label: '深色玻璃',   appearance: 'dark',  bg: '#14161c', accent: '#0a84ff' },
    { id: 'white', label: '白色毛玻璃', appearance: 'light', bg: '#eef1f6', accent: '#0a84ff' },
    { id: 'blue',  label: '浅蓝',       appearance: 'light', bg: '#e6f1ff', accent: '#0a6cf5' },
    { id: 'pink',  label: '浅粉',       appearance: 'light', bg: '#fdeef5', accent: '#ff375f' },
    { id: 'mint',  label: '薄荷绿',     appearance: 'light', bg: '#d9f5e8', accent: '#0f9d76' },
    { id: 'lavender', label: '浅紫',    appearance: 'light', bg: '#e8e2ff', accent: '#7b5cff' },
    { id: 'sand',  label: '暖沙',       appearance: 'light', bg: '#faf0e2', accent: '#c47a2b' },
    { id: 'graphite', label: '石墨蓝',  appearance: 'dark',  bg: '#1e222a', accent: '#8b9bff' }
  ]

  function themeOf(id) {
    for (var i = 0; i < THEMES.length; i++) if (THEMES[i].id === id) return THEMES[i]
    return THEMES[0]
  }

  // 尽早同步应用主题，避免启动时先闪一下深色
  var bootTheme = themeOf(api.initialTheme)
  document.documentElement.dataset.theme = bootTheme.id
  // 启动瞬间系统的真实深浅色，「跟随系统」下用来解析首帧主题
  var sysAppearance = api.initialSysAppearance === 'light' ? 'light' : 'dark'

  var el = {
    app: $('#app'),
    titlebar: $('#titlebar'),
    list: $('#note-list'),
    count: $('#note-count'),
    search: $('#search'),
    searchClear: $('#search-clear'),
    filters: $('#filters'),
    tagFilter: $('#tag-filter'),
    sortSelect: $('#sort-select'),
    title: $('#note-title'),
    content: $('#note-content'),
    preview: $('#preview'),
    stats: $('#stats'),
    saveStatus: $('#save-status'),
    modeSwitch: $('#mode-switch'),
    editorBody: $('#editor-body'),
    btnNew: $('#btn-new'),
    btnDelete: $('#btn-delete'),
    btnPin: $('#btn-pin'),
    btnStar: $('#btn-star'),
    btnArchive: $('#btn-archive'),
    tagList: $('#tag-list'),
    tagInput: $('#tag-input'),
    btnClose: $('#btn-close'),
    btnMin: $('#btn-min'),
    btnMax: $('#btn-max'),
    btnTheme: $('#btn-theme'),
    popover: $('#theme-popover'),
    themeList: $('#theme-list'),
    toggleGlow: $('#toggle-glow'),
    toggleDrift: $('#toggle-drift'),
    toggleFollow: $('#toggle-follow'),
    accentInput: $('#accent-input'),
    accentReset: $('#accent-reset'),
    winAlpha: $('#win-alpha'),
    serverLabel: $('#server-label'),
    serverChange: $('#server-change'),
    toggleTray: $('#toggle-tray'),
    quickKey: $('#quick-key'),
    popoverHint: $('#popover-hint'),
    glowPreset: $('#glow-preset'),
    toggleTypewriter: $('#toggle-typewriter'),
    btnFocus: $('#btn-focus'),
    focusHint: $('#focus-hint'),
    modal: $('#modal'),
    modalText: $('#modal-text'),
    modalCancel: $('#modal-cancel'),
    modalConfirm: $('#modal-confirm'),
    syncPill: $('#sync-pill'),
    syncText: $('#sync-text'),
    login: $('#login'),
    loginServer: $('#login-server'),
    loginAccount: $('#login-account'),
    loginError: $('#login-error'),
    loginSubmit: $('#login-submit'),
    loginOffline: $('#login-offline')
  }

  /* 设置与视图默认值：与主进程 main.js 的 DEFAULT_SETTINGS / DEFAULT_VIEW 保持一致 */
  var DEFAULT_SETTINGS = {
    winAlpha: 1,
    natOpacity: 1,
    accent: null,
    followSystem: false,
    themeByAppearance: { dark: 'dark', light: 'white' },
    glowDrift: true,
    glowPreset: 'default',
    typewriter: false,
    quickKey: 'Control+Alt+N',
    quickNoteFocus: true,
    closeToTray: false,
    tray: false
  }

  var DEFAULT_VIEW = { filter: 'all', tag: null, sortBy: 'updated', sortDir: 'desc' }

  var state = {
    notes: [],
    activeId: null,
    query: '',
    mode: 'split',
    theme: bootTheme.id,
    glow: true,
    settings: DEFAULT_SETTINGS,
    view: DEFAULT_VIEW,
    saveTimer: null,
    listTimer: null,
    searchTimer: null,
    statsTimer: null,
    previewTimer: null,
    pendingDelete: null,
    lastSaveError: false
  }

  /* 增量保存的发送账本：宿主已经知道哪些 id、它们的签名是什么。
     needFull 为真时（启动 / 登录 / 云端覆盖）先整库发一次，之后只发改动笔记。 */
  var sendState = { ids: {}, sig: {}, needFull: true, seq: 0, ackSeq: 0 }
  var listNodes = {}  // 侧边栏节点复用：id → button

  function noteSig(note) {
    return [
      note.updatedAt,
      note.title.length,
      note.content.length,
      note.tags.join(','),
      note.pinned ? 1 : 0,
      note.starred ? 1 : 0,
      note.archived ? 1 : 0
    ].join('|')
  }

  function markAllSent(notes) {
    var sig = {}
    var ids = {}
    for (var i = 0; i < notes.length; i++) {
      sig[notes[i].id] = noteSig(notes[i])
      ids[notes[i].id] = true
    }
    sendState.sig = sig
    sendState.ids = ids
    sendState.needFull = false
  }

  /* ---------------- 工具函数 ---------------- */

  function uid() {
    return 'n_' + Date.now().toString(36) + Math.random().toString(36).slice(2, 7)
  }

  function escapeHtml(str) {
    return String(str)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
  }

  function activeNote() {
    for (var i = 0; i < state.notes.length; i++) {
      if (state.notes[i].id === state.activeId) return state.notes[i]
    }
    return null
  }

  function formatTime(ts) {
    var d = new Date(ts)
    var now = new Date()
    var diff = (now - d) / 1000
    if (diff < 60) return '刚刚'
    if (diff < 3600) return Math.floor(diff / 60) + ' 分钟前'
    var pad = function (n) { return String(n).padStart(2, '0') }
    if (d.toDateString() === now.toDateString()) return pad(d.getHours()) + ':' + pad(d.getMinutes())
    var prefix = d.getFullYear() === now.getFullYear() ? '' : d.getFullYear() + '-'
    return prefix + pad(d.getMonth() + 1) + '-' + pad(d.getDate())
  }

  /* ---------------- 纯文本化 / 搜索高亮 ---------------- */

  var SNIPPET_MAX = 54
  var plainCache = {}

  /** 剥离 Markdown 符号后的展示串（摘要与搜索匹配都基于这一串） */
  function plainText(text) {
    return String(text == null ? '' : text)
      .replace(/```[\s\S]*?```/g, ' ')
      .replace(/!\[([^\]]*)\]\([^)\s]*\)/g, '$1 ')
      .replace(/\[([^\]]*)\]\([^)\s]*\)/g, '$1 ')
      .replace(/`([^`]+)`/g, '$1 ')
      .replace(/^\s{0,3}#{1,6}\s+/gm, '')
      .replace(/^\s{0,3}>\s?/gm, '')
      .replace(/^\s{0,3}([-*+]|\d+[.)])\s+/gm, '')
      .replace(/^\s{0,3}[-*_]{3,}\s*$/gm, ' ')
      .replace(/[*_~]/g, '')
      .replace(/\|/g, ' ')
      .replace(/\s+/g, ' ')
      .trim()
  }

  /** 按 updatedAt 缓存的纯文本，避免每次搜索都重新正则化全部正文 */
  function notePlain(note) {
    var key = note.id + '@' + note.updatedAt + '@' + note.content.length
    if (plainCache[key] === undefined) {
      if (Object.keys(plainCache).length > 400) plainCache = {}
      plainCache[key] = plainText(note.content)
    }
    return plainCache[key]
  }

  function shorten(text) {
    return text.length > SNIPPET_MAX ? text.slice(0, SNIPPET_MAX) + '…' : text
  }

  /** 分段 escape 后再拼 <mark>：绝不能先 escape 整串（会把实体切坏、错位） */
  function markRanges(text, ranges) {
    var out = ''
    var pos = 0
    for (var i = 0; i < ranges.length; i++) {
      var s = ranges[i][0]
      var e = ranges[i][1]
      if (s > pos) out += escapeHtml(text.slice(pos, s))
      out += '<mark class="hl">' + escapeHtml(text.slice(s, e)) + '</mark>'
      pos = e
    }
    return out + escapeHtml(text.slice(pos))
  }

  function hlHTML(text, q) {
    var t = String(text == null ? '' : text)
    if (!q) return escapeHtml(t)
    var hit = window.glassFuzzy(t, q)
    return hit && hit.positions.length ? markRanges(t, hit.positions) : escapeHtml(t)
  }

  function snippetHTML(note, q) {
    var full = notePlain(note)
    if (!full) return escapeHtml('暂无内容')
    if (!q) return escapeHtml(shorten(full))

    var hit = window.glassFuzzy(full, q)
    if (!hit || !hit.positions.length) return escapeHtml(shorten(full))

    // 以首个命中为中心取窗口，尽量让命中内容露出
    var from = Math.max(0, hit.positions[0][0] - 12)
    var win = full.slice(from, from + SNIPPET_MAX)
    var inner = window.glassFuzzy(win, q)
    return (from > 0 ? '…' : '') +
      (inner && inner.positions.length ? markRanges(win, inner.positions) : escapeHtml(win)) +
      (from + SNIPPET_MAX < full.length ? '…' : '')
  }

  /* ---------------- 筛选 / 排序 ---------------- */

  function byUpdatedDesc(list) {
    return list.slice().sort(function (a, b) { return b.updatedAt - a.updatedAt })
  }

  function sortList(list) {
    var by = state.view.sortBy
    var dir = state.view.sortDir === 'asc' ? 1 : -1
    return list.sort(function (a, b) {
      if (a.pinned !== b.pinned) return a.pinned ? -1 : 1   // 置顶组永远最前
      var r = 0
      if (by === 'title') r = (a.title || '').localeCompare(b.title || '', 'zh')
      else if (by === 'created') r = a.createdAt - b.createdAt
      else if (by === 'size') r = a.content.length - b.content.length
      else r = a.updatedAt - b.updatedAt
      return (r * dir) || (b.updatedAt - a.updatedAt)
    })
  }

  /** 当前「筛选 + 搜索」条件下的可见笔记；搜索态按相关度排序 */
  function computeList(q) {
    var v = state.view
    var base = []
    for (var i = 0; i < state.notes.length; i++) {
      var n = state.notes[i]
      if (v.filter === 'archived') { if (n.archived) base.push(n); continue }
      if (n.archived) continue
      if (v.filter === 'pinned') { if (n.pinned) base.push(n) }
      else if (v.filter === 'starred') { if (n.starred) base.push(n) }
      else if (v.filter === 'tag') { if (n.tags.indexOf(v.tag) !== -1) base.push(n) }
      else base.push(n)
    }
    if (!q) return sortList(base)

    var scored = []
    for (var j = 0; j < base.length; j++) {
      var note = base[j]
      var t = window.glassFuzzy(note.title || '', q)
      var c = window.glassFuzzy(notePlain(note), q)
      var score = -1
      if (t) score = t.score + 40                // 标题命中加权
      if (c && c.score > score) score = c.score
      if (score >= 0) scored.push({ note: note, score: score })
    }
    scored.sort(function (a, b) {
      if (a.note.pinned !== b.note.pinned) return a.note.pinned ? -1 : 1
      return (b.score - a.score) || (b.note.updatedAt - a.note.updatedAt)
    })
    return scored.map(function (x) { return x.note })
  }

  /* ---------------- 主题 ---------------- */

  function renderThemeList() {
    el.themeList.innerHTML = ''
    THEMES.forEach(function (t) {
      var btn = document.createElement('button')
      btn.className = 'theme-item' + (t.id === state.theme ? ' is-active' : '')
      btn.dataset.theme = t.id
      btn.innerHTML =
        '<span class="theme-item__dot theme-item__dot--' + t.id + '"></span>' +
        '<span>' + escapeHtml(t.label) + '</span>' +
        '<span class="theme-item__check">✓</span>'
      el.themeList.appendChild(btn)
    })
  }

  /** 把主题真正应用到 DOM，并通知主进程切换系统材质外观（浅色外观下系统亚克力才是浅色的） */
  function setTheme(id, persist) {
    var theme = themeOf(id)
    state.theme = theme.id
    document.documentElement.dataset.theme = theme.id

    Array.prototype.forEach.call(el.themeList.children, function (item) {
      item.classList.toggle('is-active', item.dataset.theme === theme.id)
    })

    api.setTheme({
      appearance: theme.appearance,
      bg: theme.bg,
      follow: state.settings.followSystem
    })

    // 主题换了 → 未自定义强调色时，色板与强调色默认值都要跟着换
    applyAccent(state.settings.accent, false)

    if (persist !== false) flushSave()
  }

  /** 用户点选主题：跟随系统时只写入「该外观对应的主题」，实际生效由 refreshTheme 决定 */
  function chooseTheme(id, persist) {
    var theme = themeOf(id)
    state.settings.themeByAppearance[theme.appearance] = theme.id
    if (!state.settings.followSystem || theme.appearance === sysAppearance) {
      setTheme(theme.id, persist)
    } else if (persist !== false) {
      flushSave()
    }
  }

  /** 跟随系统时按当前系统外观解析应生效的主题 */
  function refreshTheme(persist) {
    if (!state.settings.followSystem) return
    var slot = state.settings.themeByAppearance[sysAppearance]
    setTheme(slot || (sysAppearance === 'light' ? 'white' : 'dark'), persist)
  }

  var ACCENT_RE = /^#[0-9a-f]{6}$/i

  /** 感知亮度决定强调色上的文字用深色还是白色 */
  function accentTextFor(hex) {
    var r = parseInt(hex.slice(1, 3), 16) / 255
    var g = parseInt(hex.slice(3, 5), 16) / 255
    var b = parseInt(hex.slice(5, 7), 16) / 255
    var lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
    return lum > 0.6 ? '#101216' : '#ffffff'
  }

  /** 自定义强调色：传合法 #rrggbb 生效，传 null 回到当前主题的默认色 */
  function applyAccent(hex, persist) {
    var root = document.documentElement
    var value = typeof hex === 'string' && ACCENT_RE.test(hex) ? hex.toLowerCase() : null
    state.settings.accent = value

    if (value) {
      root.style.setProperty('--accent', value)
      root.style.setProperty('--accent-soft', 'color-mix(in srgb, ' + value + ' 22%, transparent)')
      root.style.setProperty('--accent-text', accentTextFor(value))
    } else {
      root.style.removeProperty('--accent')
      root.style.removeProperty('--accent-soft')
      root.style.removeProperty('--accent-text')
    }
    el.accentInput.value = value || themeOf(state.theme).accent

    if (persist !== false) flushSave()
  }

  function toggleThemePopover(force) {
    var open = force === undefined ? el.popover.hidden : force
    el.popover.hidden = !open
    el.btnTheme.classList.toggle('is-open', open)
    if (!open) el.quickKey.classList.remove('is-recording')
  }

  function setHint(msg) {
    el.popoverHint.hidden = !msg
    el.popoverHint.textContent = msg || ''
  }

  function applyGlow(on, persist) {
    state.glow = !!on
    document.body.classList.toggle('has-glow', state.glow)
    el.toggleGlow.checked = state.glow
    el.toggleDrift.disabled = !state.glow
    if (persist !== false) flushSave()
  }

  function applyDrift(on, persist) {
    state.settings.glowDrift = !!on
    document.body.classList.toggle('has-drift', state.settings.glowDrift)
    el.toggleDrift.checked = state.settings.glowDrift
    if (persist !== false) flushSave()
  }

  var GLOW_IDS = ['default', 'sunset', 'aqua', 'dream']

  /** 光晕配色：默认用主题自带配色，其余由 CSS 按 body[data-glow] 覆盖 */
  function applyGlowPreset(id, persist) {
    var preset = GLOW_IDS.indexOf(id) === -1 ? 'default' : id
    state.settings.glowPreset = preset
    el.glowPreset.value = preset
    document.body.dataset.glow = preset
    if (persist !== false) flushSave()
  }

  function applyTypewriter(on, persist) {
    state.settings.typewriter = !!on
    el.toggleTypewriter.checked = state.settings.typewriter
    if (state.settings.typewriter) typewriterScroll()
    if (persist !== false) flushSave()
  }

  /** 打字机滚动：把光标所在行拉到编辑区垂直中线（换行折行时按逻辑行估算） */
  function typewriterScroll() {
    if (!state.settings.typewriter) return
    var cs = getComputedStyle(el.content)
    var lh = parseFloat(cs.lineHeight)
    if (!isFinite(lh) || lh <= 0) lh = parseFloat(cs.fontSize) * 1.6 || 22

    var row = el.content.value.slice(0, el.content.selectionStart).split('\n').length - 1
    var target = Math.max(0, row * lh - el.content.clientHeight / 2 + lh / 2)
    if (Math.abs(el.content.scrollTop - target) > lh * 0.5) el.content.scrollTop = target
  }

  var focusHintTimer = null

  function setFocusMode(on) {
    var next = !!on
    document.body.classList.toggle('is-focus', next)
    el.btnFocus.classList.toggle('is-on', next)

    clearTimeout(focusHintTimer)
    if (!next) {
      el.focusHint.hidden = true
      return
    }
    el.focusHint.hidden = false
    focusHintTimer = setTimeout(function () { el.focusHint.hidden = true }, 2600)
    if (state.mode !== 'preview') el.content.focus()
  }

  function toggleFocusMode() {
    setFocusMode(!document.body.classList.contains('is-focus'))
  }

  function applyFollowSystem(on, persist) {
    state.settings.followSystem = !!on
    el.toggleFollow.checked = state.settings.followSystem
    refreshTheme(false)
    if (persist !== false) flushSave()
  }

  /** 面板透明度：只动 --win-alpha 这一个系数，文字不受影响 */
  function applyWinAlpha(percent, persist) {
    var v = Math.min(1, Math.max(0.55, (Number(percent) || 100) / 100))
    state.settings.winAlpha = v
    document.documentElement.style.setProperty('--win-alpha', String(v))
    el.winAlpha.value = String(Math.round(v * 100))
    if (persist !== false) flushSave()
  }

  /** 托盘与「关闭时最小化到托盘」是同一个开关：要能收进托盘就必须先有托盘图标 */
  function applyCloseToTray(on, persist) {
    state.settings.closeToTray = !!on
    state.settings.tray = state.settings.closeToTray
    el.toggleTray.checked = state.settings.closeToTray

    var wanted = state.settings.tray
    api.traySet(wanted).then(function (res) {
      if (!wanted || (res && res.tray)) { if (wanted) setHint(''); return }
      // 托盘创建失败 → 回滚开关，避免出现「关不掉又找不到窗口」
      state.settings.closeToTray = false
      state.settings.tray = false
      el.toggleTray.checked = false
      setHint('托盘图标创建失败，已关闭该选项')
      flushSave()
    })

    if (persist !== false) flushSave()
  }

  /** 从键盘事件推导 Electron accelerator：必须至少一个修饰键 + 一个主键 */
  function accelFromEvent(e) {
    var parts = []
    if (e.ctrlKey) parts.push('Control')
    if (e.altKey) parts.push('Alt')
    if (e.shiftKey) parts.push('Shift')
    if (e.metaKey) parts.push('Super')
    if (!parts.length) return null

    var key = ''
    var code = e.code || ''
    // 优先用物理键位：Shift+7 的 e.key 是 '&'、Alt+字母在部分键盘布局下会变符号，
    // 用 code 才能稳定得到 7 / 字母，和宿主 parseAccelerator 的键名对得上
    if (/^Key[A-Z]$/.test(code)) key = code.slice(3).toUpperCase()
    else if (/^Digit[0-9]$/.test(code)) key = code.slice(5)
    else if (/^[a-z0-9]$/i.test(e.key)) key = e.key.toUpperCase()
    else if (/^F\d{1,2}$/.test(e.key)) key = e.key
    else if (e.key === ' ') key = 'Space'
    else if (e.key === 'Enter') key = 'Return'
    else if (e.key === 'Tab') key = 'Tab'
    else if (/^(ArrowUp|ArrowDown|ArrowLeft|ArrowRight)$/.test(e.key)) key = e.key.replace('Arrow', '')
    if (!key) return null

    return parts.join('+') + '+' + key
  }

  function applyQuickKey(accel, persist) {
    var previous = state.settings.quickKey
    state.settings.quickKey = accel
    el.quickKey.value = accel
    api.shortcutSet(accel).then(function (res) {
      if (res && res.ok && res.registered) { setHint(''); return }
      // 宿主注册失败时会保留旧快捷键仍然有效：设置和输入框也回滚到旧值，
      // 不能显示一个根本没生效的新键
      state.settings.quickKey = previous
      el.quickKey.value = previous
      setHint('“' + accel + '” 已被其他程序占用，未生效，仍使用 ' + previous)
      flushSave()
    }).catch(function () {
      state.settings.quickKey = previous
      el.quickKey.value = previous
    })
    if (persist !== false) flushSave()
  }


  /* ---------------- 渲染：侧边栏 ---------------- */

  var FILTER_CHIPS = [
    { id: 'all', label: '全部' },
    { id: 'pinned', label: '置顶' },
    { id: 'starred', label: '收藏' },
    { id: 'archived', label: '归档' }
  ]

  var FLAG_SVG = {
    pin: '<svg viewBox="0 0 16 16" width="11" height="11" aria-hidden="true"><path d="M9.7 1.5 14.5 6.3l-1.4 1.4-.5-.5-2.8 2.8c.2 1.4-.3 2.6-1.4 3.6L3.9 9.1c-.9-1.1-.7-2.5.4-3.6l2.8-2.8-.5-.5z" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round"/><path d="M5.6 10.4 2 14" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>',
    star: '<svg viewBox="0 0 16 16" width="11" height="11" aria-hidden="true"><path d="M8 1.7 9.85 5.5l4.2.6-3.05 2.95.72 4.2L8 11.3l-3.72 1.95.72-4.2L2 6.1l4.2-.6z" fill="currentColor"/></svg>',
    archive: '<svg viewBox="0 0 16 16" width="11" height="11" aria-hidden="true"><path d="M1.8 3h12.4v2.9H1.8z" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round"/><path d="M2.9 5.9v6.4a.8.8 0 0 0 .8.8h8.6a.8.8 0 0 0 .8-.8V5.9" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round"/><path d="M6.3 8.6h3.4" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>'
  }

  function flagsHTML(n) {
    var out = ''
    if (n.pinned) out += '<span class="flag flag--pin" title="已置顶">' + FLAG_SVG.pin + '</span>'
    if (n.starred) out += '<span class="flag flag--star" title="已收藏">' + FLAG_SVG.star + '</span>'
    if (n.archived) out += '<span class="flag flag--archive" title="已归档">' + FLAG_SVG.archive + '</span>'
    return out
  }

  /** 生成一个筛选 chip（含计数） */
  function chipEl(cls, key, value, label, count, active) {
    var btn = document.createElement('button')
    btn.type = 'button'
    btn.className = 'filter-chip' + cls + (active ? ' is-active' : '')
    btn.dataset[key] = value
    btn.textContent = label
    var num = document.createElement('span')
    num.className = 'filter-chip__n'
    num.textContent = String(count)
    btn.appendChild(num)
    return btn
  }

  function renderFilterChips(counts) {
    el.filters.innerHTML = ''
    FILTER_CHIPS.forEach(function (c) {
      el.filters.appendChild(chipEl('', 'filter', c.id, c.label, counts[c.id] || 0,
        state.view.filter === c.id))
    })
  }

  function renderTagChips(tagNames, tagCounts) {
    el.tagFilter.innerHTML = ''
    if (!tagNames.length) {
      el.tagFilter.hidden = true
      return
    }
    el.tagFilter.hidden = false
    tagNames.slice().sort(function (a, b) {
      return (tagCounts[b] - tagCounts[a]) || a.localeCompare(b, 'zh')
    }).forEach(function (t) {
      var active = state.view.filter === 'tag' && state.view.tag === t
      el.tagFilter.appendChild(chipEl(' filter-chip--tag', 'tag', t, t, tagCounts[t], active))
    })
  }

  function renderSidebar() {
    var q = state.query.trim()
    var counts = { all: 0, pinned: 0, starred: 0, archived: 0 }
    var tagCounts = {}
    var tagNames = []

    // 归档笔记只出现在「归档」筛选中，其余筛选与标签计数都排除它们
    state.notes.forEach(function (n) {
      if (n.archived) {
        counts.archived++
        return
      }
      counts.all++
      if (n.pinned) counts.pinned++
      if (n.starred) counts.starred++
      for (var i = 0; i < n.tags.length; i++) {
        var t = n.tags[i]
        if (tagCounts[t] === undefined) {
          tagCounts[t] = 0
          tagNames.push(t)
        }
        tagCounts[t]++
      }
    })

    // 被筛选的标签已不存在时回落到「全部」，避免停在空列表
    if (state.view.filter === 'tag' && tagCounts[state.view.tag] === undefined) {
      state.view.filter = 'all'
      state.view.tag = null
    }

    renderFilterChips(counts)
    renderTagChips(tagNames, tagCounts)
    el.sortSelect.value = state.view.sortBy + ':' + state.view.sortDir

    var list = computeList(q)

    if (!list.length) {
      var empty = document.createElement('div')
      empty.className = 'list-empty'
      empty.textContent = q
        ? '没有匹配的笔记'
        : state.view.filter === 'all' ? '还没有笔记' : '该筛选下没有笔记'
      listNodes = {}
      el.list.textContent = ''
      el.list.appendChild(empty)
    } else {
      // 节点复用：只有内容真的变了才重写 innerHTML，其余只调整顺序与选中态，
      // 避免每 700ms 全量重建导致滚动抖动和布局抖动
      var frag = document.createDocumentFragment()
      var seen = {}
      list.forEach(function (n) {
        var btn = listNodes[n.id]
        if (!btn) {
          btn = document.createElement('button')
          btn.className = 'note-item'
          btn.dataset.id = n.id
          btn.dataset.sig = ''
        }
        var sig = [
          n.updatedAt, n.title.length, n.content.length, n.tags.join(','),
          n.pinned ? 1 : 0, n.starred ? 1 : 0, n.archived ? 1 : 0, q
        ].join('|')
        if (btn.dataset.sig !== sig) {
          btn.innerHTML =
            '<div class="note-item__head">' +
              '<span class="note-item__title">' + hlHTML(n.title || '无标题笔记', q) + '</span>' +
              '<span class="note-item__meta">' +
                '<span class="note-item__flags">' + flagsHTML(n) + '</span>' +
                '<span class="note-item__time">' + formatTime(n.updatedAt) + '</span>' +
              '</span>' +
            '</div>' +
            '<div class="note-item__snippet">' + snippetHTML(n, q) + '</div>'
          btn.dataset.sig = sig
        }
        btn.classList.toggle('is-active', n.id === state.activeId)
        seen[n.id] = btn
        frag.appendChild(btn)
      })
      listNodes = seen
      el.list.textContent = ''
      el.list.appendChild(frag)

      var current = el.list.querySelector('.note-item.is-active')
      if (current) current.scrollIntoView({ block: 'nearest' })
    }

    var narrow = !!q || state.view.filter !== 'all'
    el.count.textContent = narrow
      ? list.length + ' / ' + state.notes.length + ' 条'
      : state.notes.length + ' 条笔记'
  }

  /* ---------------- 渲染：编辑区 ---------------- */

  function renderEditor() {
    var note = activeNote()
    document.body.classList.toggle('is-empty', !note)

    if (!note) {
      el.title.value = ''
      el.content.value = ''
      el.preview.innerHTML = ''
      renderTagbar()
      syncFlagButtons()
      updateStats()
      return
    }

    el.title.value = note.title
    el.content.value = note.content
    renderTagbar()
    syncFlagButtons()
    renderPreview()
    updateStats()
  }

  /* ---------------- 标签条 / 置顶收藏归档 ---------------- */

  function renderTagbar() {
    var note = activeNote()
    el.tagList.innerHTML = ''
    el.tagInput.value = ''
    el.tagInput.disabled = !note
    if (!note) return

    note.tags.forEach(function (t) {
      var pill = document.createElement('span')
      pill.className = 'tag-pill'
      pill.dataset.tag = t
      var text = document.createElement('span')
      text.className = 'tag-pill__text'
      text.textContent = t
      var x = document.createElement('button')
      x.type = 'button'
      x.className = 'tag-pill__x'
      x.title = '移除标签'
      x.textContent = '×'
      pill.appendChild(text)
      pill.appendChild(x)
      el.tagList.appendChild(pill)
    })
  }

  function syncFlagButtons() {
    var note = activeNote()
    el.btnPin.disabled = !note
    el.btnStar.disabled = !note
    el.btnArchive.disabled = !note
    el.btnPin.classList.toggle('is-on', !!(note && note.pinned))
    el.btnStar.classList.toggle('is-on', !!(note && note.starred))
    el.btnArchive.classList.toggle('is-on', !!(note && note.archived))
    el.btnPin.title = note && note.pinned ? '取消置顶' : '置顶'
    el.btnStar.title = note && note.starred ? '取消收藏' : '收藏'
    el.btnArchive.title = note && note.archived ? '取消归档' : '归档'
  }

  function toggleFlag(field) {
    var note = activeNote()
    if (!note) return
    note[field] = !note[field]
    note.updatedAt = Date.now()
    syncFlagButtons()
    renderSidebar()
    flushSave()
  }

  /** 追加一个标签（去 # → 去重 → 单个 ≤16 字符 → 最多 8 个） */
  function addTag(raw) {
    var note = activeNote()
    if (!note) return
    var tag = cleanTags([raw])[0]
    if (!tag || note.tags.indexOf(tag) !== -1) return
    if (note.tags.length >= 8) return
    note.tags.push(tag)
    note.updatedAt = Date.now()
    renderTagbar()
    renderSidebar()
    flushSave()
  }

  function removeTag(tag) {
    var note = activeNote()
    if (!note) return
    var next = note.tags.filter(function (t) { return t !== tag })
    if (next.length === note.tags.length) return
    note.tags = next
    note.updatedAt = Date.now()
    renderTagbar()
    renderSidebar()
    flushSave()
  }

  function renderPreview() {
    var note = activeNote()
    el.preview.innerHTML = note ? window.renderMarkdown(note.content) : ''
    markBrokenImages()
    enhanceCodeBlocks()
  }

  /** 给每个代码块加一个「复制」按钮（预览重建后重新挂上） */
  function enhanceCodeBlocks() {
    Array.prototype.forEach.call(el.preview.querySelectorAll('pre'), function (pre) {
      if (pre.querySelector('.md-copy')) return
      var btn = document.createElement('button')
      btn.type = 'button'
      btn.className = 'md-copy'
      btn.textContent = '复制'
      btn.title = '复制这段代码'
      pre.appendChild(btn)
    })
  }

  function copyPlain(text, btn) {
    var done = function () {
      if (!btn) return
      btn.textContent = '已复制'
      btn.classList.add('is-done')
      setTimeout(function () {
        btn.textContent = '复制'
        btn.classList.remove('is-done')
      }, 1200)
    }
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(done).catch(function () { fallbackCopy(text); done() })
    } else {
      fallbackCopy(text)
      done()
    }
  }

  function fallbackCopy(text) {
    var ta = document.createElement('textarea')
    ta.value = text
    ta.style.position = 'fixed'
    ta.style.opacity = '0'
    document.body.appendChild(ta)
    ta.select()
    try { document.execCommand('copy') } catch (err) { /* 剪贴板不可用时不打扰用户 */ }
    document.body.removeChild(ta)
  }

  /** 附件被删除/移动时把图片标为缺失，避免出现浏览器默认的破图图标 */
  function markBrokenImages() {
    Array.prototype.forEach.call(el.preview.querySelectorAll('img.md-img'), function (img) {
      // 已加载结束且自然宽度为 0 → 加载失败；尚未结束的挂监听
      if (img.complete) {
        if (!img.naturalWidth) img.classList.add('is-missing')
      } else {
        img.addEventListener('error', function () { img.classList.add('is-missing') })
      }
    })
  }

  function updateStats() {
    var text = el.content.value
    var cjk = (text.match(/[\u3400-\u9fff\u3040-\u30ff]/g) || []).length
    var words = (text.match(/[A-Za-z0-9][A-Za-z0-9'’-]*/g) || []).length
    var lines = text ? text.split('\n').length : 0
    el.stats.textContent = '字数 ' + (cjk + words) + ' · 行数 ' + lines + ' · 字符 ' + text.length
  }

  /* ---------------- 保存 ---------------- */

  function setSaveStatus(kind) {
    var map = { saving: '保存中…', saved: '已保存', error: '保存失败', pending: '已存本地 · 待同步' }
    el.saveStatus.dataset.state = kind
    el.saveStatus.textContent = map[kind] || ''
  }

  function payload() {
    return {
      notes: state.notes,
      activeId: state.activeId,
      mode: state.mode,
      theme: state.theme,
      glow: state.glow,
      themeBg: themeOf(state.theme).bg,
      settings: state.settings,
      view: state.view
    }
  }

  /** 增量载荷：顺序表 + 改过的笔记 + 删掉的 id，正文不再整库搬运 */
  function deltaPayload() {
    var ids = []
    var notes = []
    var removed = []
    var current = {}
    for (var i = 0; i < state.notes.length; i++) {
      var n = state.notes[i]
      ids.push(n.id)
      current[n.id] = true
      if (!sendState.sig[n.id] || sendState.sig[n.id] !== noteSig(n)) notes.push(n)
    }
    for (var id in sendState.ids) {
      if (!current[id]) removed.push(id)
    }
    return {
      ids: ids,
      notes: notes,
      removed: removed,
      activeId: state.activeId,
      mode: state.mode,
      theme: state.theme,
      glow: state.glow,
      themeBg: themeOf(state.theme).bg,
      settings: state.settings,
      view: state.view
    }
  }

  function snapshotSigs(notes) {
    var sig = {}
    for (var i = 0; i < notes.length; i++) sig[notes[i].id] = noteSig(notes[i])
    return sig
  }

  /**
   * 保存状态机：needFull → 整库；否则 → 增量。
   * 宿主回 needFull（缓存对不上）时自动补一次整库，再切回增量。
   */
  function saveNow(sync) {
    // 登录换库进行中：state 里还是上一个账号的内容，这时候落盘会串库
    if (state.switching) return Promise.resolve({ ok: false, stale: true })
    var seq = ++sendState.seq
    if (sendState.needFull) {
      var allNotes = state.notes.slice()
      var allSigs = snapshotSigs(allNotes)
      var full = sync ? api.saveStoreSync(payload()) : api.saveStore(payload())
      return full.then(function (res) {
        if (res && res.ok && seq >= sendState.ackSeq) {
          sendState.ackSeq = seq
          sendState.sig = allSigs
          sendState.ids = {}
          for (var i = 0; i < allNotes.length; i++) sendState.ids[allNotes[i].id] = true
          sendState.needFull = false
        }
        return res
      })
    }

    var delta = deltaPayload()
    var sentSigs = snapshotSigs(delta.notes)
    return api.saveStoreDelta(delta).then(function (res) {
      if (res && res.needFull) {
        sendState.needFull = true
        return saveNow(sync)
      }
      if (res && res.ok && seq >= sendState.ackSeq) {
        sendState.ackSeq = seq
        sendState.ids = {}
        for (var i = 0; i < delta.ids.length; i++) sendState.ids[delta.ids[i]] = true
        for (var id in sentSigs) sendState.sig[id] = sentSigs[id]
        for (var j = 0; j < delta.removed.length; j++) delete sendState.sig[delta.removed[j]]
      }
      return res
    })
  }

  function scheduleSave() {
    setSaveStatus('saving')
    clearTimeout(state.saveTimer)
    state.saveTimer = setTimeout(flushSave, 450)

    // 列表排序/摘要延迟刷新，避免打字时条目跳动
    clearTimeout(state.listTimer)
    state.listTimer = setTimeout(renderSidebar, 700)
  }

  function flushSave() {
    clearTimeout(state.saveTimer)
    clearTimeout(state.listTimer)
    state.saveTimer = null
    state.listTimer = null
    // 设置以渲染侧为唯一写入方，单向同步给主进程（托盘 / 全局快捷键 / 材质）
    api.syncSettings(state.settings)
    saveNow(false).then(function (res) {
      if (res && res.stale) return  // 账号切换中作废的保存不算失败
      if (!res || !res.ok) { state.lastSaveError = true; setSaveStatus('error'); return }
      state.lastSaveError = false
      // 已登录但服务器不可达 / 有冲突：明确告诉用户「本地已存、待同步」
      setSaveStatus(res.cloud && res.cloud.pending ? 'pending' : 'saved')
      scheduleMaybeReloadFromRemote()
    }).catch(function () {
      state.lastSaveError = true
      setSaveStatus('error')
    })
  }

  /** 同步落盘：窗口即将隐藏 / 退出时用，确保最后一段输入不丢；返回落盘 Promise */
  function flushSaveSync() {
    clearTimeout(state.saveTimer)
    clearTimeout(state.listTimer)
    state.saveTimer = null
    state.listTimer = null
    try {
      return saveNow(true)
    } catch (err) {
      return Promise.reject(err)
    }
  }

  /* ---------------- 笔记操作 ---------------- */

  function createNote() {
    var now = Date.now()
    var note = {
      id: uid(), title: '', content: '',
      createdAt: now, updatedAt: now,
      tags: [], pinned: false, starred: false, archived: false
    }
    state.notes.unshift(note)
    state.activeId = note.id

    // 清空搜索并回到「全部」，保证新笔记一定可见
    state.query = ''
    el.search.value = ''
    el.searchClear.hidden = true
    state.view.filter = 'all'
    state.view.tag = null

    renderSidebar()
    renderEditor()
    el.title.focus()
    flushSave()
  }

  function requestDelete() {
    var note = activeNote()
    if (!note) return
    state.pendingDelete = note.id
    el.modalText.textContent = '「' + (note.title || '无标题笔记') + '」将被永久删除，此操作无法撤销。'
    el.modal.hidden = false
    requestAnimationFrame(function () { el.modalConfirm.focus() })
  }

  function closeModal() {
    el.modal.hidden = true
    state.pendingDelete = null
    el.btnDelete.focus()
  }

  function confirmDelete() {
    var id = state.pendingDelete
    el.modal.hidden = true
    state.pendingDelete = null
    if (!id) return

    state.notes = state.notes.filter(function (n) { return n.id !== id })
    var rest = byUpdatedDesc(state.notes)
    state.activeId = rest.length ? rest[0].id : null

    renderSidebar()
    renderEditor()
    flushSave()
  }

  function openNote(id) {
    if (id === state.activeId) return
    state.activeId = id
    renderSidebar()
    renderEditor()
    flushSave()
  }

  function setMode(mode) {
    state.mode = mode
    el.editorBody.dataset.mode = mode
    Array.prototype.forEach.call(el.modeSwitch.children, function (btn) {
      btn.classList.toggle('is-active', btn.dataset.mode === mode)
    })
  }

  /* ---------------- 事件绑定 ---------------- */

  el.list.addEventListener('click', function (e) {
    var item = e.target.closest('.note-item')
    if (item) openNote(item.dataset.id)
  })

  el.btnNew.addEventListener('click', createNote)
  el.btnDelete.addEventListener('click', requestDelete)

  el.search.addEventListener('input', function () {
    state.query = el.search.value
    el.searchClear.hidden = !state.query
    // 搜索去抖：每个按键都全库 fuzzy 在几百条笔记时会拖慢输入
    clearTimeout(state.searchTimer)
    state.searchTimer = setTimeout(renderSidebar, 120)
  })

  el.searchClear.addEventListener('click', function () {
    el.search.value = ''
    state.query = ''
    el.searchClear.hidden = true
    renderSidebar()
    el.search.focus()
  })

  // 筛选：全部 / 置顶 / 收藏 / 归档 / 标签
  function setFilter(filter, tag) {
    state.view.filter = filter
    state.view.tag = filter === 'tag' ? tag : null
    renderSidebar()
    flushSave()
  }

  el.filters.addEventListener('click', function (e) {
    var btn = e.target.closest('.filter-chip')
    if (btn) setFilter(btn.dataset.filter)
  })

  el.tagFilter.addEventListener('click', function (e) {
    var btn = e.target.closest('.filter-chip')
    if (btn) setFilter('tag', btn.dataset.tag)
  })

  el.sortSelect.addEventListener('change', function () {
    var parts = el.sortSelect.value.split(':')
    state.view.sortBy = parts[0]
    state.view.sortDir = parts[1] === 'asc' ? 'asc' : 'desc'
    renderSidebar()
    flushSave()
  })

  // 标签条：× 移除标签，点文字按该标签筛选
  el.tagList.addEventListener('click', function (e) {
    var x = e.target.closest('.tag-pill__x')
    if (x) {
      removeTag(x.parentNode.dataset.tag)
      return
    }
    var text = e.target.closest('.tag-pill__text')
    if (text) setFilter('tag', text.parentNode.dataset.tag)
  })

  el.tagInput.addEventListener('keydown', function (e) {
    if (e.key === 'Enter') {
      e.preventDefault()
      addTag(el.tagInput.value)
      return
    }
    if (e.key === 'Backspace' && !el.tagInput.value) {
      var note = activeNote()
      if (note && note.tags.length) {
        e.preventDefault()
        removeTag(note.tags[note.tags.length - 1])
      }
      return
    }
    if (e.key === 'Escape') el.tagInput.blur()
  })

  el.tagInput.addEventListener('blur', function () {
    if (el.tagInput.value.trim()) addTag(el.tagInput.value)
  })

  // 置顶 / 收藏 / 归档
  el.btnPin.addEventListener('click', function () { toggleFlag('pinned') })
  el.btnStar.addEventListener('click', function () { toggleFlag('starred') })
  el.btnArchive.addEventListener('click', function () { toggleFlag('archived') })

  el.title.addEventListener('input', function () {
    var note = activeNote()
    if (!note) return
    note.title = el.title.value
    note.updatedAt = Date.now()
    scheduleSave()
  })

  el.content.addEventListener('input', function () {
    var note = activeNote()
    if (!note) return
    note.content = el.content.value
    note.updatedAt = Date.now()
    scheduleSave()
    // 字数统计要对全文跑正则，大笔记下没必要每键一次
    clearTimeout(state.statsTimer)
    state.statsTimer = setTimeout(updateStats, 180)

    clearTimeout(state.previewTimer)
    state.previewTimer = setTimeout(renderPreview, 120)
  })

  el.modeSwitch.addEventListener('click', function (e) {
    var btn = e.target.closest('button[data-mode]')
    if (!btn) return
    setMode(btn.dataset.mode)
    flushSave()
  })

  // 主题选择
  el.btnTheme.addEventListener('click', function (e) {
    e.stopPropagation()
    toggleThemePopover()
  })

  el.themeList.addEventListener('click', function (e) {
    var item = e.target.closest('.theme-item')
    if (!item) return
    chooseTheme(item.dataset.theme)
    toggleThemePopover(false)
  })

  el.toggleGlow.addEventListener('change', function () {
    applyGlow(el.toggleGlow.checked)
  })

  el.toggleDrift.addEventListener('change', function () {
    applyDrift(el.toggleDrift.checked)
  })

  el.toggleFollow.addEventListener('change', function () {
    applyFollowSystem(el.toggleFollow.checked)
  })

  el.accentInput.addEventListener('input', function () {
    applyAccent(el.accentInput.value)
  })

  el.accentReset.addEventListener('click', function () {
    applyAccent(null)
  })


  el.winAlpha.addEventListener('input', function () {
    applyWinAlpha(el.winAlpha.value)
  })

  el.toggleTray.addEventListener('change', function () {
    applyCloseToTray(el.toggleTray.checked)
  })

  el.glowPreset.addEventListener('change', function () {
    applyGlowPreset(el.glowPreset.value)
  })

  el.toggleTypewriter.addEventListener('change', function () {
    applyTypewriter(el.toggleTypewriter.checked)
  })

  el.btnFocus.addEventListener('click', toggleFocusMode)

  // 打字机滚动：只在打字（input）时把光标行居中
  el.content.addEventListener('input', function () {
    typewriterScroll()
  })

  // 快速记一笔：点击后进入录制态，按下组合键即生效
  el.quickKey.addEventListener('click', function () {
    el.quickKey.classList.add('is-recording')
    el.quickKey.value = '按下新的组合键…'
    el.quickKey.focus()
  })

  el.quickKey.addEventListener('keydown', function (e) {
    if (!el.quickKey.classList.contains('is-recording')) return
    e.preventDefault()
    e.stopPropagation() // 避免 Ctrl+N 之类的全局快捷键在录制时被触发

    if (e.key === 'Escape') {
      el.quickKey.classList.remove('is-recording')
      el.quickKey.value = state.settings.quickKey
      setHint('')
      el.quickKey.blur()
      return
    }

    var accel = accelFromEvent(e)
    if (!accel) {
      setHint('请至少按住 Ctrl / Alt / Shift / Win 之一，再搭一个字母或数字')
      return
    }
    applyQuickKey(accel)
    el.quickKey.blur()
    toggleThemePopover(false)
  })

  document.addEventListener('click', function (e) {
    if (el.popover.hidden) return
    if (e.target.closest('.theme-wrap')) return
    toggleThemePopover(false)
  })

  // 弹窗
  el.modalConfirm.addEventListener('click', confirmDelete)
  el.modalCancel.addEventListener('click', closeModal)
  el.modal.addEventListener('click', function (e) {
    if (e.target.hasAttribute('data-dismiss')) closeModal()
  })

  // 编辑区快捷键：Tab 缩进、加粗/斜体/行内代码/删除线、标题、列表、引用、代码块、移行、删行
  el.content.addEventListener('keydown', function (e) {
    var mod = e.ctrlKey || e.metaKey
    var shift = e.shiftKey
    var key = e.key.toLowerCase()

    // Alt+↑/↓ 上下移动当前行（与多行编辑器一致的操作习惯）
    if (e.altKey && (e.key === 'ArrowUp' || e.key === 'ArrowDown')) {
      e.preventDefault()
      moveLine(e.key === 'ArrowUp' ? -1 : 1)
      return
    }

    // Enter 续行：列表 / 待办清单自动补前缀，空项则结束列表
    if (e.key === 'Enter' && !mod && !e.altKey) {
      if (autoContinueLine()) e.preventDefault()
      return
    }

    if (e.key === 'Tab') {
      e.preventDefault()
      insertText('  ')
      return
    }

    if (!mod) return

    if (key === 'b') { e.preventDefault(); wrapSelection('**', '**'); return }
    if (key === 'i') { e.preventDefault(); wrapSelection('*', '*'); return }
    if (key === 'e') { e.preventDefault(); wrapSelection('`', '`'); return }
    if (key === 'k' && shift) { e.preventDefault(); deleteLine(); return }
    if (key === 'k') { e.preventDefault(); wrapSelection('[', '](url)'); return }
    if (key === 'x' && shift) { e.preventDefault(); wrapSelection('~~', '~~'); return }
    if (key === 'q' && shift) { e.preventDefault(); toggleBlock('quote'); return }
    if (key === 'c' && shift) { e.preventDefault(); insertCodeBlock(); return }
    if (shift && (key === '7' || e.key === '&')) { e.preventDefault(); toggleBlock('ol'); return }
    if (shift && (key === '8' || e.key === '*')) { e.preventDefault(); toggleBlock('ul'); return }
    if (shift && (key === '9' || e.key === '(')) { e.preventDefault(); toggleBlock('task'); return }
    if (key === '1' || key === '2' || key === '3') {
      e.preventDefault()
      setHeading(Number(key))
    }
  })

  /* ---------------- 编辑增强：行级操作工具 ---------------- */

  var HEADING_RE = /^(#{1,6})\s+/
  var QUOTE_RE = /^(\s*)>\s?/
  // 前缀都保留缩进，以便嵌套内容在开关时不会丢层级
  var UL_RE = /^(\s*)[-*+]\s+(?!\[)/
  var OL_RE = /^(\s*)\d+[.)]\s+/
  var TASK_RE = /^(\s*)[-*+]\s+\[[ xX]\]\s+/

  /** pos 所在行的范围（不含换行符） */
  function lineRange(value, pos) {
    var start = value.lastIndexOf('\n', pos - 1) + 1
    var end = value.indexOf('\n', pos)
    if (end === -1) end = value.length
    return { start: start, end: end, text: value.slice(start, end) }
  }

  /** 对选区覆盖的每一行做变换；返回是否真的改了内容 */
  function eachLine(transform) {
    var value = el.content.value
    var from = value.lastIndexOf('\n', el.content.selectionStart - 1) + 1
    var to = value.indexOf('\n', el.content.selectionEnd)
    if (to === -1) to = value.length

    var changed = false
    var out = value.slice(from, to).split('\n').map(function (line) {
      var next = transform(line)
      if (next !== line) changed = true
      return next
    })
    if (!changed) return false

    el.content.setRangeText(out.join('\n'), from, to, 'select')
    el.content.dispatchEvent(new Event('input'))
    return true
  }

  /** 剥掉行首的引用 / 待办 / 有序 / 无序标记（保留缩进，可处理嵌套） */
  function stripPrefix(line) {
    var out = line
      .replace(QUOTE_RE, '$1')
      .replace(TASK_RE, '$1')
      .replace(OL_RE, '$1')
      .replace(UL_RE, '$1')
    return out === line ? out : stripPrefix(out)
  }

  /** 拆出行首缩进，新增前缀时加在缩进之后 */
  function splitIndent(line) {
    var pad = /^\s*/.exec(line)[0]
    return { pad: pad, body: line.slice(pad.length) }
  }

  /** 列表 / 引用：已是同类则取消，否则先剥掉原前缀再换成目标前缀（缩进始终保留） */
  function toggleBlock(kind) {
    return eachLine(function (line) {
      var pad = /^\s*/.exec(line)[0]
      var stripped = stripPrefix(line)          // 保留缩进、去掉所有前缀
      var bare = stripped.replace(/^\s+/, '')   // 加新前缀时要避开缩进
      var isQuote = QUOTE_RE.test(line)
      var isUl = /^\s*[-*+]\s+(?!\[)/.test(line)
      var isOl = /^\s*\d+[.)]\s+/.test(line)
      var isTask = TASK_RE.test(line)

      if (kind === 'quote') return isQuote ? stripped : pad + '> ' + bare
      if (kind === 'ul') return isUl ? stripped : pad + '- ' + bare
      if (kind === 'ol') return isOl ? stripped : pad + '1. ' + bare
      return isTask ? stripped : pad + '- [ ] ' + bare
    })
  }

  function setHeading(level) {
    return eachLine(function (line) {
      var parts = splitIndent(line)
      var m = HEADING_RE.exec(parts.body)
      if (m && m[1].length === level) return parts.pad + parts.body.replace(HEADING_RE, '')
      return parts.pad + '#'.repeat(level) + ' ' + parts.body.replace(HEADING_RE, '')
    })
  }

  function moveLine(dir) {
    var value = el.content.value
    var caret = el.content.selectionStart
    var cur = lineRange(value, caret)

    if (dir < 0) {
      if (cur.start === 0) return
      var prev = lineRange(value, cur.start - 1)
      // 向上移：与上一行整体交换，块内容是「当前行 + 换行 + 上一行」
      el.content.setRangeText(cur.text + '\n' + prev.text, prev.start, cur.end, 'preserve')
      var up = caret - (prev.text.length + 1)
      el.content.setSelectionRange(up, up)
    } else {
      if (cur.end >= value.length) return
      var next = lineRange(value, cur.end + 1)
      // 向下移：与下一行整体交换，块内容是「下一行 + 换行 + 当前行」
      el.content.setRangeText(next.text + '\n' + cur.text, cur.start, next.end, 'preserve')
      var down = caret + (next.text.length + 1)
      el.content.setSelectionRange(down, down)
    }
    el.content.dispatchEvent(new Event('input'))
  }

  function deleteLine() {
    var value = el.content.value
    var from = value.lastIndexOf('\n', el.content.selectionStart - 1) + 1
    var to = value.indexOf('\n', el.content.selectionEnd)
    if (to === -1) {
      to = value.length
      if (from > 0) from -= 1 // 末行连带前一个换行一起删，否则会留下空行
    } else {
      to += 1
    }
    var caret = Math.max(0, Math.min(from, value.length - (to - from)))
    el.content.setRangeText('', from, to, 'preserve')
    el.content.setSelectionRange(caret, caret)
    el.content.dispatchEvent(new Event('input'))
  }

  function insertCodeBlock() {
    var value = el.content.value
    var s = el.content.selectionStart
    var e = el.content.selectionEnd
    var sel = value.slice(s, e)
    var lead = s === 0 || value.charAt(s - 1) === '\n' ? '' : '\n'
    var trail = e === value.length || value.charAt(e) === '\n' ? '' : '\n'
    el.content.setRangeText(lead + '```\n' + sel + '\n```' + trail, s, e, 'end')
    el.content.dispatchEvent(new Event('input'))
  }

  var AUTO_LINE_RE = /^(\s*)([-*+]|\d+[.)])(\s+)(\[[ xX]\]\s+)?/

  /** Enter 续行：光标必须在行尾，空列表项则去掉前缀结束列表 */
  function autoContinueLine() {
    var value = el.content.value
    var s = el.content.selectionStart
    if (s !== el.content.selectionEnd) return false

    var cur = lineRange(value, s)
    if (s !== cur.end) return false

    var m = AUTO_LINE_RE.exec(cur.text)
    if (!m) return false

    var rest = cur.text.slice(m[0].length)
    if (!rest.trim()) {
      el.content.setRangeText(m[1], cur.start, cur.end, 'end')
      el.content.dispatchEvent(new Event('input'))
      return true
    }

    var marker = m[2]
    var ordered = /^(\d+)([.)])$/.exec(marker)
    if (ordered) marker = String(Number(ordered[1]) + 1) + ordered[2]
    var box = m[4] ? '[ ] ' : ''

    el.content.setRangeText('\n' + m[1] + marker + m[3] + box, s, s, 'end')
    el.content.dispatchEvent(new Event('input'))
    return true
  }

  function insertText(text) {
    var start = el.content.selectionStart
    var end = el.content.selectionEnd
    el.content.setRangeText(text, start, end, 'end')
    el.content.dispatchEvent(new Event('input'))
  }

  function wrapSelection(prefix, suffix) {
    var start = el.content.selectionStart
    var end = el.content.selectionEnd
    var value = el.content.value
    var selected = value.slice(start, end)
    el.content.setRangeText(prefix + selected + suffix, start, end, 'select')

    if (!selected) {
      var caret = start + prefix.length
      el.content.setSelectionRange(caret, caret)
    }
    el.content.focus()
    el.content.dispatchEvent(new Event('input'))
  }

  /* ---------------- 任务清单：预览区点击复选框 → 回写正文 ---------------- */

  var TASK_LINE_RE = /^(\s*)([-*+]|\d+[.)])(\s+)\[([ xX])\]/ // 与 markdown.js 的任务识别保持一致

  el.preview.addEventListener('click', function (e) {
    var copy = e.target.closest('.md-copy')
    if (copy) {
      var pre = copy.parentNode
      var code = pre.querySelector('code')
      copyPlain(code ? code.textContent : pre.textContent, copy)
      return
    }

    var box = e.target.closest('input[type="checkbox"][data-line]')
    if (!box) return
    toggleTaskAtLine(Number(box.dataset.line))
  })

  function toggleTaskAtLine(lineIndex) {
    var note = activeNote()
    if (!note) return

    var lines = el.content.value.split('\n')
    var line = Number.isInteger(lineIndex) ? lines[lineIndex] : undefined
    var m = line ? TASK_LINE_RE.exec(line) : null

    // 预览 DOM 可能落后于正文（120ms 防抖），校验失败说明 DOM 过期 → 先重建预览
    if (!m) {
      renderPreview()
      return
    }

    var next = m[4].toLowerCase() === 'x' ? ' ' : 'x'
    var newLine = line.slice(0, m.index) + m[1] + m[2] + m[3] +
      '[' + next + ']' + line.slice(m.index + m[0].length)

    // 精确定位到该行的字符偏移，用 setRangeText 保留光标与滚动位置
    var start = 0
    for (var i = 0; i < lineIndex; i++) start += lines[i].length + 1

    el.content.setRangeText(newLine, start, start + line.length, 'preserve')
    note.content = el.content.value
    note.updatedAt = Date.now()

    renderPreview()
    updateStats()
    scheduleSave()
  }

  /* ---------------- 图片：粘贴 / 拖拽插入（存到附件目录，正文只留文件名） ---------------- */

  var IMAGE_MIME_RE = /^image\/(png|jpeg|gif|webp|bmp|svg\+xml)$/i

  function imageFilesFrom(dataTransfer) {
    var files = []
    var items = dataTransfer && dataTransfer.items
    if (!items) return files
    for (var i = 0; i < items.length; i++) {
      if (items[i].kind !== 'file' || !IMAGE_MIME_RE.test(items[i].type)) continue
      var f = items[i].getAsFile()
      if (f) files.push(f)
    }
    return files
  }

  /** 图片是块级元素：插入时按需补换行，避免和相邻文字挤在同一段 */
  function insertImageMarkdown(rel, alt) {
    var value = el.content.value
    var start = el.content.selectionStart
    var end = el.content.selectionEnd
    var lead = start === 0 || value.slice(0, start).slice(-1) === '\n' ? '' : '\n'
    var trail = end === value.length || value.charAt(end) === '\n' ? '' : '\n'
    el.content.setRangeText(lead + '![' + alt + '](' + rel + ')' + trail, start, end, 'end')
    el.content.dispatchEvent(new Event('input'))
  }

  /** 落盘 + 在光标处插入 Markdown 图片语法；返回 Promise 便于测试等待 */
  function insertImageFile(file, atEnd) {
    var note = activeNote()
    if (!note) {
      createNote()
      note = activeNote()
      if (!note) return Promise.resolve({ ok: false, message: '没有可写入的笔记' })
    }
    if (file.size > 8 * 1024 * 1024) {
      setSaveStatus('error')
      return Promise.resolve({ ok: false, message: '图片超过 8MB 限制' })
    }

    var alt = String(file.name || '')
      .replace(/\.[a-z0-9]+$/i, '')
      .replace(/[()[\]]/g, '')
      .slice(0, 40) || '图片'

    return file.arrayBuffer().then(function (buf) {
      return api.attachSave({ mime: file.type, bytes: new Uint8Array(buf), name: file.name })
    }).then(function (res) {
      if (!res || !res.ok) {
        setSaveStatus('error')
        console.error('[attach] 图片保存失败：', res && res.message)
        return res || { ok: false }
      }
      if (atEnd) {
        var end = el.content.value.length
        el.content.setSelectionRange(end, end)
      }
      insertImageMarkdown(res.rel, alt)
      return res
    }).catch(function (err) {
      setSaveStatus('error')
      console.error('[attach] 插入图片异常：', err)
      return { ok: false, message: String((err && err.message) || err) }
    })
  }

  // 粘贴：仅在剪贴板里确有图片时才接管，纯文本粘贴保持默认行为
  el.content.addEventListener('paste', function (e) {
    var files = imageFilesFrom(e.clipboardData)
    if (!files.length) return
    e.preventDefault()
    files.forEach(function (f) { insertImageFile(f) })
  })

  // 拖拽：dragover 必须 preventDefault，否则 drop 不会触发
  function allowImageDrag(e) {
    if (!e.dataTransfer || e.dataTransfer.types.indexOf('Files') === -1) return
    e.preventDefault()
    e.dataTransfer.dropEffect = 'copy'
  }

  el.content.addEventListener('dragover', function (e) {
    allowImageDrag(e)
  })

  el.content.addEventListener('drop', function (e) {
    var files = imageFilesFrom(e.dataTransfer)
    if (!files.length) return
    e.preventDefault()
    files.forEach(function (f) { insertImageFile(f) })
  })

  el.preview.addEventListener('dragover', function (e) {
    if (!e.dataTransfer || e.dataTransfer.types.indexOf('Files') === -1) return
    allowImageDrag(e)
    el.preview.classList.add('drag-over')
  })

  el.preview.addEventListener('dragleave', function () {
    el.preview.classList.remove('drag-over')
  })

  el.preview.addEventListener('drop', function (e) {
    el.preview.classList.remove('drag-over')
    var files = imageFilesFrom(e.dataTransfer)
    if (!files.length) return
    e.preventDefault()
    // 预览区没有光标，统一追加到正文末尾
    files.forEach(function (f) { insertImageFile(f, true) })
  })

  // 拖到窗口其它位置时阻止 Electron 默认的「用文件替换当前页面」
  window.addEventListener('dragover', function (e) { e.preventDefault() })
  window.addEventListener('drop', function (e) { e.preventDefault() })

  // 全局快捷键：Ctrl+N 新建、Ctrl+S 保存、Ctrl+F 搜索
  document.addEventListener('keydown', function (e) {
    var modalOpen = !el.modal.hidden

    if (e.key === 'Escape') {
      if (modalOpen) { clickQuiet(closeModal); return }
      if (!el.popover.hidden) { clickQuiet(function () { toggleThemePopover(false) }); return }
      if (el.quickKey.classList.contains('is-recording')) { el.quickKey.blur(); return }
      if (document.activeElement === el.search && el.search.value) { el.searchClear.click(); return }
      if (document.body.classList.contains('is-focus')) setFocusMode(false)
      return
    }

    if (modalOpen) return // 弹窗打开时不响应其他快捷键，避免误操作

    var mod = e.ctrlKey || e.metaKey
    if (!mod) return
    var key = e.key.toLowerCase()
    if (key === 'n') {
      e.preventDefault()
      createNote()
    } else if (key === 's') {
      e.preventDefault()
      flushSave()
    } else if (key === 'f' && e.shiftKey) {
      e.preventDefault()
      toggleFocusMode()
    } else if (key === 'f') {
      e.preventDefault()
      el.search.focus()
      el.search.select()
    }
  })

  // 避免视图按钮在失焦动画期间被键盘“幽灵点击”
  function clickQuiet(fn) { fn() }

  /* ---------------- 窗口控制 ---------------- */

  el.btnMin.addEventListener('click', function () { api.minimize() })
  el.btnClose.addEventListener('click', function () { api.close() })

  function syncMaximized(isMax) {
    document.body.classList.toggle('is-maximized', !!isMax)
  }

  el.btnMax.addEventListener('click', function () {
    api.toggleMaximize().then(syncMaximized)
  })

  api.onMaximizeChange(syncMaximized)

  /* ---------------- 系统集成：跟随系统外观 / 托盘 / 全局快捷键 ---------------- */

  api.onSysAppearance(function (payload) {
    sysAppearance = payload && payload.appearance === 'light' ? 'light' : 'dark'
    refreshTheme(false) // 只切 DOM，不回调主进程，避免 themeSource 来回摆动
  })

  api.onQuickNote(function (payload) {
    flushSaveSync() // 先落盘当前笔记，绝不改动已有内容
    createNote()
    if (!payload || payload.focus !== false) el.title.focus()
  })

  api.onBeforeHide(function () {
    flushSaveSync()
  })

  // 退出：先等最后一次落盘回执再让宿主销毁窗口，避免关窗那一刻的输入丢失
  api.onBeforeQuit(function () {
    var settle = function () { if (api.quitReady) api.quitReady() }
    try {
      Promise.resolve(flushSaveSync()).then(settle, settle)
    } catch (err) {
      settle()
    }
  })

  api.onToggleCloseToTray(function () {
    applyCloseToTray(!state.settings.closeToTray)
  })


  // 窗口被遮挡 / 最小化时暂停光晕动画：动画在 backdrop-filter 之后，会每帧重新模糊
  document.addEventListener('visibilitychange', function () {
    document.body.classList.toggle('is-hidden', document.hidden)
  })

  el.titlebar.addEventListener('dblclick', function (e) {
    if (e.target.closest('.winctl') || e.target.closest('.segmented') ||
        e.target.closest('.theme-wrap') || e.target.closest('.titlebar-btn')) return
    api.toggleMaximize().then(syncMaximized)
  })

  // 窗口失焦 / 关闭前落盘，避免丢内容；失焦也意味着不再打扰输入，补做推迟的远端重载
  window.addEventListener('blur', function () {
    if (state.saveTimer) flushSave()
    if (!el.popover.hidden) toggleThemePopover(false)
    scheduleMaybeReloadFromRemote()
  })

  el.title.addEventListener('blur', scheduleMaybeReloadFromRemote)
  el.content.addEventListener('blur', scheduleMaybeReloadFromRemote)

  window.addEventListener('beforeunload', function () {
    api.saveStoreSync(payload())
  })

  /* ---------------- 初始化 ---------------- */

  function cleanTags(raw) {
    var out = []
    var arr = Array.isArray(raw) ? raw : []
    for (var i = 0; i < arr.length; i++) {
      if (typeof arr[i] !== 'string') continue
      var tag = arr[i].replace(/^#/, '').trim().slice(0, 16)
      if (!tag || out.indexOf(tag) !== -1) continue
      out.push(tag)
      if (out.length >= 8) break
    }
    return out
  }

  function normalize(raw) {
    var now = Date.now()
    return (Array.isArray(raw) ? raw : [])
      .filter(function (n) { return n && typeof n === 'object' })
      .map(function (n) {
        return {
          id: typeof n.id === 'string' && n.id ? n.id : uid(),
          title: typeof n.title === 'string' ? n.title : '',
          content: typeof n.content === 'string' ? n.content : '',
          createdAt: typeof n.createdAt === 'number' ? n.createdAt : now,
          updatedAt: typeof n.updatedAt === 'number' ? n.updatedAt : now,
          tags: cleanTags(n.tags),
          pinned: n.pinned === true,
          starred: n.starred === true,
          archived: n.archived === true
        }
      })
  }

  /* 设置合并：只取已知字段，缺失项回落到默认值 */
  function mergeSettings(raw) {
    var src = raw && typeof raw === 'object' ? raw : {}
    var byApp = src.themeByAppearance && typeof src.themeByAppearance === 'object' ? src.themeByAppearance : {}
    state.settings = {
      winAlpha: typeof src.winAlpha === 'number' ? src.winAlpha : DEFAULT_SETTINGS.winAlpha,
      natOpacity: typeof src.natOpacity === 'number' ? src.natOpacity : DEFAULT_SETTINGS.natOpacity,
      accent: typeof src.accent === 'string' && /^#[0-9a-f]{6}$/i.test(src.accent) ? src.accent.toLowerCase() : null,
      followSystem: src.followSystem === true,
      themeByAppearance: {
        dark: themeOf(byApp.dark || 'dark').id,
        light: themeOf(byApp.light || 'white').id
      },
      glowDrift: src.glowDrift !== false,
      glowPreset: GLOW_IDS.indexOf(src.glowPreset) === -1 ? 'default' : src.glowPreset,
      typewriter: src.typewriter === true,
      quickKey: typeof src.quickKey === 'string' && src.quickKey.trim()
        ? src.quickKey.trim() : DEFAULT_SETTINGS.quickKey,
      quickNoteFocus: src.quickNoteFocus !== false,
      closeToTray: src.closeToTray === true,
      tray: src.tray === true
    }
  }

  function mergeView(raw) {
    var src = raw && typeof raw === 'object' ? raw : {}
    var filter = ['all', 'pinned', 'starred', 'archived', 'tag'].indexOf(src.filter) !== -1 ? src.filter : 'all'
    state.view = {
      filter: filter,
      tag: filter === 'tag' && typeof src.tag === 'string' && src.tag ? src.tag.slice(0, 16) : null,
      sortBy: ['updated', 'created', 'title', 'size'].indexOf(src.sortBy) !== -1 ? src.sortBy : 'updated',
      sortDir: src.sortDir === 'asc' ? 'asc' : 'desc'
    }
  }

  /** 把 state.settings 里的外观 / 系统集成项一次性落到 DOM（启动时用） */
  function applyAppearanceSettings(persist) {
    // 跟随系统时必须按系统当前外观解析，否则会把「另一套外观」的主题错误地套上来
    var target = state.settings.followSystem
      ? (state.settings.themeByAppearance[sysAppearance] || (sysAppearance === 'light' ? 'white' : 'dark'))
      : state.theme
    setTheme(target, false)

    applyAccent(state.settings.accent, false)
    applyDrift(state.settings.glowDrift, false)
    applyGlowPreset(state.settings.glowPreset, false)
    applyTypewriter(state.settings.typewriter, false)
    el.toggleFollow.checked = state.settings.followSystem
    applyWinAlpha(Math.round(state.settings.winAlpha * 100), false)

    // 托盘与全局快捷键已由主进程在窗口创建前按 store 恢复，这里只回填 UI
    el.toggleTray.checked = state.settings.closeToTray
    el.quickKey.value = state.settings.quickKey
    setHint('')

    if (persist !== false) flushSave()
  }

  /** 用一份 store 覆盖当前视图状态（启动、登录成功后共用） */
  function applyStore(store) {
    state.notes = normalize(store && store.notes)
    // 整库被替换（启动 / 登录 / 云端覆盖）：缓存不再可信，下一次保存走整库
    sendState.needFull = true
    sendState.sig = {}
    sendState.ids = {}
    listNodes = {}
    pendingRemoteReload = false
    clearTimeout(reloadTimer)
    state.lastSaveError = false

    var hasActive = store && store.activeId &&
      state.notes.some(function (n) { return n.id === store.activeId })
    state.activeId = hasActive ? store.activeId
      : (state.notes.length ? byUpdatedDesc(state.notes)[0].id : null)

    setMode((store && store.mode) || 'split')
    state.theme = themeOf((store && store.theme) || state.theme).id
    applyGlow(store && store.glow !== undefined ? store.glow : state.glow, false)
    mergeSettings(store && store.settings)
    mergeView(store && store.view)
    applyAppearanceSettings(false)

    renderSidebar()
    renderEditor()
  }

  /* ---------------- 账号与云端同步 ---------------- */

  var cloud = { loggedIn: false, account: '', server: '', online: false, pending: false }

  function updateCloudUI(status) {
    if (status) cloud = status
    var label = '未登录'
    var kind = 'idle'
    if (cloud.loggedIn) {
      if (!cloud.online) { label = '离线 · 点击重试'; kind = 'offline' }
      else if (cloud.pending) { label = '待同步 · 点击'; kind = 'pending' }
      else { label = '云端已同步'; kind = 'ok' }
    }
    el.syncPill.dataset.state = kind
    el.syncText.textContent = label
    el.syncPill.title = cloud.loggedIn
      ? ('账号：' + cloud.account + ' · ' + cloud.server + '\n在「外观主题 → 服务器」里可以改地址')
      : '点击登录账号'
    // 设置面板里的当前服务器（去掉协议头，避免过长）
    if (el.serverLabel) {
      el.serverLabel.textContent = cloud.server
        ? String(cloud.server).replace(/^https?:\/\//i, '')
        : '未连接'
      el.serverLabel.title = cloud.server || '尚未连接服务器'
    }
    document.body.classList.toggle('is-offline', !!cloud.loggedIn && !cloud.online)
    // 后台推送成功/失败时，顺手把状态栏的「待同步」收回或亮起；
    // 但本地保存失败的红字不能被这里的「已同步」覆盖掉
    if (cloud.loggedIn && cloud.pending) setSaveStatus('pending')
    else if (cloud.loggedIn && cloud.online && !cloud.pending && !state.lastSaveError) setSaveStatus('saved')
  }

  /* target：'server' 聚焦服务器地址，其它值聚焦账号 */
  function showLogin(target) {
    el.login.hidden = false
    el.loginError.hidden = true
    el.loginOffline.textContent = cloud.loggedIn ? '取消，返回当前账号' : '先离线查看本地笔记'
    api.authState().then(function (status) {
      if (status && status.server) el.loginServer.value = status.server
      if (status && status.account) el.loginAccount.value = status.account
      var input = target === 'server' ? el.loginServer : el.loginAccount
      input.focus()
      if (target === 'server') input.select()
    })
  }

  function doLogin() {
    var server = el.loginServer.value.trim()
    var account = el.loginAccount.value.trim()
    el.loginError.hidden = true
    el.loginSubmit.disabled = true
    el.loginSubmit.textContent = '连接中…'
    // 登录期间暂停所有保存：state 里还是旧账号的笔记
    state.switching = true

    api.login(server, account).then(function (res) {
      if (!res || !res.ok) throw new Error((res && res.message) || '登录失败')
      applyStore(res.store)
      if (res.attachBase) window.glassImageBase = res.attachBase
      el.login.hidden = true
      updateCloudUI(res.status)
      setSaveStatus('saved')
      setHint('已连接 ' + res.server)
      return api.syncStatus()
    }).then(function (status) {
      updateCloudUI(status)
    }).catch(function (err) {
      el.loginError.textContent = err && err.message ? err.message : '登录失败'
      el.loginError.hidden = false
    }).then(function () {
      el.loginSubmit.disabled = false
      el.loginSubmit.textContent = '进入星页'
      state.switching = false
    })
  }

  function onSyncPill() {
    if (!cloud.loggedIn) { showLogin(true); return }
    if (!cloud.online && !cloud.pending) {
      setHint('正在重连服务器…')
    } else if (!cloud.pending) {
      setHint('已是最新，无需同步')
      return
    } else {
      setHint('正在以本机内容覆盖服务器…')
    }
    api.syncNow().then(function (res) {
      updateCloudUI(res && res.status)
      if (res && res.ok) {
        setSaveStatus('saved')
        setHint('已同步到服务器')
      } else {
        setHint((res && res.message) || '同步失败，请检查服务器')
      }
    }).catch(function () {
      setHint('同步失败，请检查服务器')
    })
  }

  /** 宿主拉到别的设备的改动后，重新载入库（正在输入时不打断，记下来等失焦/保存完再补做） */
  var pendingRemoteReload = false
  var reloadTimer = null

  function editorBusy() {
    if (state.saveTimer) return true
    var active = document.activeElement
    return !!(active && (active.id === 'note-title' || active.id === 'note-content'))
  }

  function reloadFromRemote() {
    if (editorBusy()) { pendingRemoteReload = true; return }
    pendingRemoteReload = false
    api.loadStore().then(function (store) {
      applyStore(store)
      setSaveStatus(state.lastSaveError ? 'error' : 'saved')
      setHint('已同步另一台设备的改动')
    }).catch(function () {})
  }

  /** 延后一拍执行：失焦常常发生在点击预览区复选框/按钮的同一拍，别把这次点击冲掉 */
  function scheduleMaybeReloadFromRemote() {
    if (!pendingRemoteReload || editorBusy()) return
    clearTimeout(reloadTimer)
    reloadTimer = setTimeout(function () {
      if (!pendingRemoteReload || editorBusy()) return
      reloadFromRemote()
    }, 80)
  }

  function initCloud() {
    api.onSyncStatus(updateCloudUI)
    if (api.onStoreRemote) api.onStoreRemote(reloadFromRemote)
    api.onAttachBase(function (payload) {
      if (payload && payload.baseUrl) {
        window.glassImageBase = payload.baseUrl
        renderPreview()
      }
    })
    el.syncPill.addEventListener('click', onSyncPill)
    el.loginSubmit.addEventListener('click', doLogin)
    el.loginAccount.addEventListener('keydown', function (e) { if (e.key === 'Enter') doLogin() })
    el.loginServer.addEventListener('keydown', function (e) { if (e.key === 'Enter') doLogin() })
    el.loginOffline.addEventListener('click', function () {
      el.login.hidden = true
      setSaveStatus('saved')
      setHint('离线查看：登录后才能同步到服务器')
    })

    // 已登录后也能改服务器地址 / 换账号
    el.serverChange.addEventListener('click', function () {
      toggleThemePopover(false)
      setHint('修改地址后点「进入星页」，即可连接到新的服务器')
      showLogin('server')
    })

    api.authState().then(function (status) {
      updateCloudUI(status)
      if (!status.loggedIn) showLogin(false)
      else if (!status.online) setHint('离线：修改会先存本地，恢复后点右上角「待同步」上传')
    })
  }

  function boot() {
    // 附件目录的 file:// 绝对地址，供 Markdown 预览解析相对图片名
    window.glassImageBase = api.initialAttachBase || ''

    renderThemeList()
    applyGlow(api.initialGlow, false)
    initCloud()

    api.loadStore().then(function (store) {
      applyStore(store)
      return api.isMaximized()
    }).then(function (isMax) {
      syncMaximized(isMax)
    }).catch(function (err) {
      console.error('[boot] 初始化失败：', err)
      setSaveStatus('error')
    })
  }

  boot()
})()
