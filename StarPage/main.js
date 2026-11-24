'use strict'

const { app, BrowserWindow, ipcMain, shell, nativeTheme, globalShortcut, Tray, Menu, nativeImage, screen } = require('electron')
const path = require('path')
const fs = require('fs')
const os = require('os')
const { pathToFileURL } = require('url')

// Windows 11 (build >= 22000) 支持系统级 Acrylic 亚克力材质（真实背景模糊）
const winBuildNumber = process.platform === 'win32' ? Number((os.release().split('.')[2] || '0')) : 0
const supportsAcrylic = process.platform === 'win32' && winBuildNumber >= 22000

// 主题 id → 系统外观。浅色主题必须切到 light，系统亚克力才会呈现浅色，
// 否则深色亚克力叠在浅色 tint 上仍会发灰。
const THEME_APPEARANCE = {
  dark: 'dark', white: 'light', blue: 'light', pink: 'light',
  mint: 'light', lavender: 'light', sand: 'light', graphite: 'dark'
}
const THEME_BG = {
  dark: '#14161c', white: '#eef1f6', blue: '#e6f1ff', pink: '#fdeef5',
  mint: '#d9f5e8', lavender: '#e8e2ff', sand: '#faf0e2', graphite: '#1e222a'
}

// 窗口底层材质固定为云母：Windows 的系统级亚克力是给浮层用的，用在主窗口上会整块
// 渲染成灰底；运行时来回切材质还会造成窗口卡死，因此不再提供切换。
const WINDOW_MATERIAL = supportsAcrylic ? 'mica' : 'none'
const GLOW_PRESETS = ['default', 'sunset', 'aqua', 'dream']
const FILTERS = ['all', 'pinned', 'starred', 'archived', 'tag']
const SORT_KEYS = ['updated', 'created', 'title', 'size']

const DEFAULT_SETTINGS = {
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

const DEFAULT_VIEW = { filter: 'all', tag: null, sortBy: 'updated', sortDir: 'desc' }

let mainWindow = null
let tray = null
let isQuitting = false
let currentMaterial = 'none'
let currentThemeBg = THEME_BG.dark
let lastSysAppearance = ''

// 自实现的最大化：无边框 + 系统材质窗口在 Windows 上走系统最大化时，偶发「状态已最大化但窗口边界没变」，
// 因此改为自己把窗口贴合当前显示器工作区，并记录还原边界。
let fitToScreen = false
let fitArea = null
let restoreBounds = null

// 托盘图标：32x32 RGBA PNG，直接内联 base64，避免额外的二进制资源与打包配置
const TRAY_ICON_PNG = 'iVBORw0KGgoAAAANSUhEUgAAACAAAAAgCAYAAABzenr0AAAAuklEQVR42u3XMQ6EIBAF0DmEx6Cwp9ljeANuQG3tJSz3GDZbcxEO8Tck2mw0OyqTAUPxK4R5QQMjASDNUAPUAjAAHADPjFvn3AZYAAFAvJiwrnEJMNwo/JvhLMBmLL7FngEEAUDgAoxA8S2GA3CCAMcB+L3Jff+KRB0r6dkDgK8XkCkVA9o3oP4KluUTx3HaTRoTB/zbdnHAPL8PdyCN5QSoH8Xql5H6dVxEQ6LekhXRlBbRlrc/o+cDvsQPAL6tgY+XAAAAAElFTkSuQmCC'

// 主进程持有的设置镜像：渲染进程是唯一写入方，通过 settings:sync 单向同步过来
let settingsMirror = { ...DEFAULT_SETTINGS }
let registeredQuickKey = null

// 品牌更名：界面显示「星页」，用户数据（笔记 / 附件 / 缓存）统一放在 %APPDATA%\StarPage
app.setPath('userData', path.join(app.getPath('appData'), 'StarPage'))

// 数据按账号隔离：未登录时用 _local，登录后每个账号一份本地缓存与附件目录
const accountKey = () => (cloud.account ? encodeURIComponent(cloud.account) : '_local')
// 注意：目录名不能用 cache —— Windows 下会与 Chromium 自己的 Cache 目录重名
const storeFile = () => path.join(app.getPath('userData'), 'data', accountKey() + '.json')
const attachDir = () => path.join(app.getPath('userData'), 'attachments', accountKey())

// 首次以新名字启动时，把旧目录（glass-note）里的笔记与附件搬过来，避免改名丢数据
function migrateLegacyUserData() {
  const target = app.getPath('userData')
  const legacy = path.join(app.getPath('appData'), 'glass-note')
  if (path.resolve(legacy) === path.resolve(target)) return
  if (!fs.existsSync(legacy) || fs.existsSync(path.join(target, 'data', '_local.json'))) return
  try {
    fs.mkdirSync(path.join(target, 'data'), { recursive: true })
    const srcStore = path.join(legacy, 'notes.json')
    if (fs.existsSync(srcStore)) fs.copyFileSync(srcStore, path.join(target, 'data', '_local.json'))
    const srcAtt = path.join(legacy, 'attachments')
    if (fs.existsSync(srcAtt)) fs.cpSync(srcAtt, path.join(target, 'attachments', '_local'), { recursive: true })
  } catch (err) {
    console.error('[migrate] 旧数据迁移失败：', err)
  }
}

// 早期版本把 notes.json 放在用户目录根部、附件平铺在 attachments/ 下，
// 现在按账号分目录（data/<账号>.json、attachments/<账号>/），启动时搬一次
function migrateRootStore() {
  const dataDir = path.join(app.getPath('userData'), 'data')
  const legacy = path.join(app.getPath('userData'), 'notes.json')
  try {
    fs.mkdirSync(dataDir, { recursive: true })
    if (!fs.existsSync(path.join(dataDir, '_local.json')) && fs.existsSync(legacy)) {
      fs.copyFileSync(legacy, path.join(dataDir, '_local.json'))
    }
    // 早期测试版本误把存档写进了 Chromium 的 cache/ 目录，这里把 *.json 捡回来
    const oldCache = path.join(app.getPath('userData'), 'cache')
    if (fs.existsSync(oldCache)) {
      for (const ent of fs.readdirSync(oldCache, { withFileTypes: true })) {
        if (!ent.isFile() || !/\.json$/i.test(ent.name)) continue
        const dst = path.join(dataDir, ent.name)
        if (fs.existsSync(dst)) continue
        fs.copyFileSync(path.join(oldCache, ent.name), dst)
      }
    }
    const oldAtt = path.join(app.getPath('userData'), 'attachments')
    const newAtt = path.join(oldAtt, '_local')
    if (fs.existsSync(oldAtt)) {
      fs.mkdirSync(newAtt, { recursive: true })
      for (const ent of fs.readdirSync(oldAtt, { withFileTypes: true })) {
        if (!ent.isFile()) continue
        fs.renameSync(path.join(oldAtt, ent.name), path.join(newAtt, ent.name))
      }
    }
  } catch (err) {
    console.error('[migrate] 本地缓存迁移失败：', err)
  }
}

/* ---------------- 数据清洗 ---------------- */

function clamp(value, min, max, fallback) {
  const n = Number(value)
  if (!Number.isFinite(n)) return fallback
  return Math.min(max, Math.max(min, n))
}

function bool(value, fallback) {
  return typeof value === 'boolean' ? value : fallback
}

function oneOf(value, list, fallback) {
  return list.indexOf(value) !== -1 ? value : fallback
}

function cleanTags(raw) {
  const out = []
  const arr = Array.isArray(raw) ? raw : []
  for (const item of arr) {
    if (typeof item !== 'string') continue
    const tag = item.replace(/^#/, '').trim().slice(0, 16)
    if (!tag || out.indexOf(tag) !== -1) continue
    out.push(tag)
    if (out.length >= 8) break
  }
  return out
}

function sanitizeNote(n, now) {
  return {
    id: typeof n.id === 'string' && n.id ? n.id : 'n_' + now.toString(36) + Math.random().toString(36).slice(2, 7),
    title: typeof n.title === 'string' ? n.title : '',
    content: typeof n.content === 'string' ? n.content : '',
    createdAt: typeof n.createdAt === 'number' ? n.createdAt : now,
    updatedAt: typeof n.updatedAt === 'number' ? n.updatedAt : now,
    tags: cleanTags(n.tags),
    pinned: bool(n.pinned, false),
    starred: bool(n.starred, false),
    archived: bool(n.archived, false)
  }
}

function sanitizeNotes(raw) {
  const now = Date.now()
  return (Array.isArray(raw) ? raw : [])
    .filter((n) => n && typeof n === 'object')
    .map((n) => sanitizeNote(n, now))
}

function sanitizeSettings(raw) {
  const src = raw && typeof raw === 'object' ? raw : {}
  const byApp = src.themeByAppearance && typeof src.themeByAppearance === 'object' ? src.themeByAppearance : {}
  return {
    material: WINDOW_MATERIAL,
    winAlpha: clamp(src.winAlpha, 0.55, 1, 1),
    natOpacity: clamp(src.natOpacity, 0.5, 1, 1),
    accent: typeof src.accent === 'string' && /^#[0-9a-f]{6}$/i.test(src.accent) ? src.accent.toLowerCase() : null,
    followSystem: bool(src.followSystem, false),
    themeByAppearance: {
      dark: THEME_APPEARANCE[byApp.dark] ? byApp.dark : 'dark',
      light: THEME_APPEARANCE[byApp.light] ? byApp.light : 'white'
    },
    glowDrift: bool(src.glowDrift, true),
    glowPreset: oneOf(src.glowPreset, GLOW_PRESETS, 'default'),
    typewriter: bool(src.typewriter, false),
    quickKey: typeof src.quickKey === 'string' && src.quickKey.trim() ? src.quickKey.trim().slice(0, 48) : DEFAULT_SETTINGS.quickKey,
    quickNoteFocus: bool(src.quickNoteFocus, true),
    closeToTray: bool(src.closeToTray, false),
    tray: bool(src.tray, false)
  }
}

function sanitizeView(raw) {
  const src = raw && typeof raw === 'object' ? raw : {}
  const filter = oneOf(src.filter, FILTERS, 'all')
  return {
    filter,
    tag: filter === 'tag' && typeof src.tag === 'string' ? src.tag.slice(0, 16) : null,
    sortBy: oneOf(src.sortBy, SORT_KEYS, 'updated'),
    sortDir: src.sortDir === 'asc' ? 'asc' : 'desc'
  }
}

/* ---------------- 读写 store ---------------- */

function defaultStore() {
  return {
    notes: [],
    activeId: null,
    mode: 'split',
    theme: 'dark',
    glow: true,
    themeBg: THEME_BG.dark,
    settings: { ...DEFAULT_SETTINGS },
    view: { ...DEFAULT_VIEW }
  }
}

function readStore() {
  try {
    const raw = fs.readFileSync(storeFile(), 'utf8')
    const parsed = JSON.parse(raw)
    if (parsed && Array.isArray(parsed.notes)) return parsed
  } catch (err) {
    if (err && err.code !== 'ENOENT') console.error('[store] 读取失败：', err)
  }
  return defaultStore()
}

function writeStore(payload) {
  const file = storeFile()
  const tmp = `${file}.tmp`
  const theme = THEME_APPEARANCE[payload?.theme] ? payload.theme : 'dark'
  const settings = sanitizeSettings(payload?.settings)
  const view = sanitizeView(payload?.view)
  const data = {
    notes: sanitizeNotes(payload?.notes),
    activeId: typeof payload?.activeId === 'string' ? payload.activeId : null,
    mode: oneOf(payload?.mode, ['edit', 'split', 'preview'], 'split'),
    theme,
    glow: payload?.glow !== false,
    themeBg: THEME_BG[theme],
    settings: {
      ...settings,
      material: settings.material,
      winAlpha: settings.winAlpha,
      natOpacity: settings.natOpacity
    },
    view
  }
  fs.mkdirSync(path.dirname(file), { recursive: true })
  fs.writeFileSync(tmp, JSON.stringify(data, null, 2), 'utf8')
  fs.renameSync(tmp, file)
  return data
}

/* ---------------- 云端同步：账号 / 拉取 / 推送 / 附件 ---------------- */

const CONFIG_DEFAULT = { server: 'http://127.0.0.1:8787', account: '', revision: 0, pending: false }
const configFile = () => path.join(app.getPath('userData'), 'config.json')

let cloud = { ...CONFIG_DEFAULT }
let cloudOnline = false
let cloudPushing = false
let pushTimer = null
let healthTimer = null

function readConfigFile() {
  try {
    const parsed = JSON.parse(fs.readFileSync(configFile(), 'utf8'))
    if (parsed && typeof parsed === 'object') return { ...CONFIG_DEFAULT, ...parsed }
  } catch (err) {
    if (err && err.code !== 'ENOENT') console.error('[config] 读取失败：', err)
  }
  return { ...CONFIG_DEFAULT }
}

function saveConfigFile(patch) {
  cloud = { ...cloud, ...patch }
  try {
    fs.mkdirSync(path.dirname(configFile()), { recursive: true })
    fs.writeFileSync(configFile(), JSON.stringify(cloud, null, 2), 'utf8')
  } catch (err) {
    console.error('[config] 写入失败：', err)
  }
}

function cloudStatus() {
  return {
    loggedIn: !!cloud.account,
    account: cloud.account,
    server: cloud.server,
    online: cloudOnline,
    pending: !!cloud.pending,
    revision: cloud.revision
  }
}

function pushStatus() {
  if (mainWindow && !mainWindow.isDestroyed()) mainWindow.webContents.send('sync:status', cloudStatus())
}

function serverUrl(suffix, params) {
  const base = String(cloud.server || CONFIG_DEFAULT.server).replace(/\/+$/, '')
  const url = new URL(base + suffix)
  if (params) for (const key of Object.keys(params)) url.searchParams.set(key, String(params[key]))
  return url.toString()
}

async function requestJSON(url, options, timeoutMs) {
  const ctl = new AbortController()
  const timer = setTimeout(() => ctl.abort(), timeoutMs || 8000)
  try {
    const res = await fetch(url, { ...options, signal: ctl.signal })
    const text = await res.text()
    let data = null
    try { data = JSON.parse(text) } catch (err) { data = null }
    return { status: res.status, data }
  } catch (err) {
    // fetch 的原始报错（AbortError / ECONNREFUSED）对用户没有意义，这里翻成人话
    if (err && (err.name === 'AbortError' || err.name === 'TimeoutError')) {
      throw new Error('连接超时：服务器地址不可达，或 8787 端口被防火墙 / 云安全组拦截')
    }
    // Node 的 fetch 只报「fetch failed」，真正的原因在 err.cause 里（ECONNREFUSED 等）
    const cause = (err && err.cause) || {}
    const raw = String((err && err.message) || err) + ' ' + String(cause.code || '') + ' ' + String(cause.message || '')
    if (/ECONNREFUSED/i.test(raw)) throw new Error('服务器拒绝连接：该地址的 8787 端口没有服务在运行')
    if (/ENOTFOUND|EAI_AGAIN/i.test(raw)) throw new Error('找不到服务器：请检查 IP 地址是否正确')
    if (/ECONNRESET|EHOSTUNREACH|ENETUNREACH/i.test(raw)) throw new Error('网络不可达：请检查服务器是否在线、端口是否放行')
    throw new Error('无法连接服务器：' + String((err && err.message) || err))
  } finally {
    clearTimeout(timer)
  }
}

/** 服务器端空库：用于「首次登录时把本机已有笔记推上去」 */
function isEmptyStore(store) {
  return !store || !Array.isArray(store.notes) || store.notes.length === 0
}

async function cloudPut(store, force) {
  const res = await requestJSON(serverUrl('/api/store'), {
    method: 'PUT',
    headers: { 'Content-Type': 'application/json', 'X-Account': cloud.account },
    body: JSON.stringify({
      store,
      baseRevision: cloud.revision,
      force: !!force,
      // 正文里仍在引用的图片名单：服务器据此删掉已从笔记中移除的旧图
      attachments: Object.keys(referencedAttachments(sanitizeNotes(store?.notes)))
    })
  }, 20000)
  if (res.status === 409 && res.data) {
    cloudOnline = true
    cloud.pending = true
    saveConfigFile({ revision: Number(res.data.revision) || 0, pending: true })
    return { ok: false, conflict: true, store: res.data.store }
  }
  if (!res.data || !res.data.ok) throw new Error((res.data && res.data.message) || '服务器拒绝了这次保存')
  cloudOnline = true
  saveConfigFile({ revision: Number(res.data.revision) || 0, pending: false })
  return { ok: true, revision: cloud.revision }
}

/** 自动推送：失败或冲突时只标记待同步，等用户手动点「同步」 */
async function cloudPush(force) {
  if (!cloud.account) return { ok: false, message: '尚未登录账号' }
  if (cloudPushing) return { ok: false, busy: true }
  cloudPushing = true
  try {
    const res = await cloudPut(readStore(), force)
    if (res.conflict) return { ok: false, conflict: true, store: res.store }
    return res
  } catch (err) {
    cloudOnline = false
    cloud.pending = true
    saveConfigFile({ pending: true })
    return { ok: false, message: String((err && err.message) || '无法连接服务器') }
  } finally {
    cloudPushing = false
    pushStatus()
  }
}

function scheduleCloudPush() {
  if (!cloud.account) return
  saveConfigFile({ pending: true })
  clearTimeout(pushTimer)
  pushTimer = setTimeout(() => { cloudPush(false) }, 900)
  pushStatus()
}

async function uploadAttachment(name, buf) {
  if (!cloud.account) return
  await requestJSON(serverUrl('/api/attachment', { account: cloud.account, name }), {
    method: 'POST',
    headers: { 'Content-Type': 'application/octet-stream', 'X-Account': cloud.account },
    body: buf
  }, 30000)
}

/** 登录后把服务器上已有、本机没有的附件补下来 */
async function pullAttachments() {
  if (!cloud.account) return
  const list = await requestJSON(serverUrl('/api/attachments', { account: cloud.account }), {
    headers: { 'X-Account': cloud.account }
  }, 15000)
  if (!list.data || !list.data.ok) return
  const dir = ensureAttachDir()
  for (const name of list.data.names) {
    if (!isSafeAttachName(name)) continue
    const file = path.join(dir, name)
    if (fs.existsSync(file)) continue
    try {
      const res = await fetch(serverUrl('/api/attachment', { account: cloud.account, name }), {
        headers: { 'X-Account': cloud.account }
      })
      if (!res.ok) continue
      fs.writeFileSync(file, Buffer.from(await res.arrayBuffer()))
    } catch (err) {
      console.error('[attach] 下载失败：', name, err)
    }
  }
}

async function cloudLogin(server, accountRaw) {
  // 切换账号前先取当前（通常是未登录 _local）的本地数据，用于首次登录时把本机内容推上去
  const localBefore = readStore()
  const account = String(accountRaw || '').trim()
  let serverClean = String(server || '').trim().replace(/\/+$/, '')
  if (!serverClean) serverClean = CONFIG_DEFAULT.server
  if (!/^https?:\/\/[^\s]+$/i.test(serverClean)) {
    throw new Error('服务器地址需以 http:// 或 https:// 开头')
  }
  if (!account) throw new Error('请填写账号')

  // 切换前记录原账号/服务器：仅当换了服务器（迁移）或本来就未登录时，
  // 才允许把本机数据推到空库；同服务器换账号不应把上一个账号的笔记带过去。
  const prevAccount = cloud.account
  const prevServer = cloud.server

  // 先直接向目标地址请求，成功前不动当前配置：输错地址时不会丢掉原来的登录状态
  const res = await requestJSON(new URL(serverClean + '/api/login').toString(), {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ account })
  }, 10000)
  if (!res.data || !res.data.ok) throw new Error((res.data && res.data.message) || '登录失败，请检查服务器地址')

  const logged = String(res.data.account || account)
  saveConfigFile({ server: serverClean, account: logged, revision: Number(res.data.revision) || 1, pending: false })
  cloudOnline = true

  let store = res.data.store
  let seeded = false
  // 只有「首次登录」或「同一账号换服务器」才把本机数据推到空库；
  // 换账号（尤其是换到另一台服务器的别人账号）不应把上一个账号的笔记带过去
  const canSeed = !prevAccount || (prevAccount === logged && prevServer !== serverClean)
  // 服务器是空库而本机有笔记：直接把本机数据推上去，避免看起来「数据没了」
  if (canSeed && isEmptyStore(store) && Array.isArray(localBefore.notes) && localBefore.notes.length) {
    await cloudPut(localBefore, true)
    store = localBefore
    seeded = true
  }
  const saved = writeStore(store)

  // 首次入库时，把旧本地附件一并搬进该账号目录并上传
  if (seeded) {
    try {
      const legacyAtt = path.join(app.getPath('userData'), 'attachments', '_local')
      if (fs.existsSync(legacyAtt)) {
        const dir = ensureAttachDir()
        for (const name of fs.readdirSync(legacyAtt)) {
          if (!isSafeAttachName(name)) continue
          const src = path.join(legacyAtt, name)
          const dst = path.join(dir, name)
          if (!fs.existsSync(dst)) fs.copyFileSync(src, dst)
          await uploadAttachment(name, fs.readFileSync(dst))
        }
      }
    } catch (err) {
      console.error('[attach] 首次上传本地附件失败：', err)
    }
  }

  await pullAttachments()
  pushStatus()
  return { ok: true, store: saved, account: logged, server: serverClean, status: cloudStatus(), attachBase: attachBaseUrl() }
}

async function checkHealth() {
  try {
    const res = await requestJSON(serverUrl('/api/health'), {}, 4000)
    const online = !!(res.data && res.data.ok)
    if (online !== cloudOnline) {
      cloudOnline = online
      pushStatus()
    }
    // 网络恢复后自动补传离线期间的改动（含删除笔记），不用等用户再编辑一次
    if (online && cloud.account && cloud.pending && !cloudPushing) cloudPush(false)
  } catch (err) {
    if (cloudOnline) {
      cloudOnline = false
      pushStatus()
    }
  }
}

/* ---------------- 附件目录 ---------------- */

const MIME_EXT = {
  'image/png': '.png',
  'image/jpeg': '.jpg',
  'image/gif': '.gif',
  'image/webp': '.webp',
  'image/bmp': '.bmp',
  'image/svg+xml': '.svg'
}

const MAX_ATTACH_BYTES = 8 * 1024 * 1024

function ensureAttachDir() {
  const dir = attachDir()
  fs.mkdirSync(dir, { recursive: true })
  return dir
}

function attachBaseUrl() {
  return pathToFileURL(ensureAttachDir() + path.sep).href
}

function safeAttachName(raw, mime) {
  const ext = MIME_EXT[mime] || '.png'
  const base = String(raw || '')
    .replace(/\.[a-z0-9]+$/i, '')
    .replace(/[^\w.-]/g, '')
    .slice(0, 40)
  return (base ? base + '_' : 'img_') + Date.now().toString(36) + Math.random().toString(36).slice(2, 6) + ext
}

function isSafeAttachName(name) {
  return typeof name === 'string' && /^[\w.-]+$/.test(name) && name.indexOf('..') === -1
}

// 扫描（含归档笔记在内的）全部正文，取出被引用的附件文件名
function referencedAttachments(notes) {
  const refs = {}
  for (const note of notes) {
    const text = String(note.content || '')
    const re = /\]\(\s*([^)\s]+)\s*\)/g
    let m
    while ((m = re.exec(text)) !== null) {
      const raw = m[1]
      if (/^(https?:|data:|file:|blob:)/i.test(raw)) continue
      refs[decodeURIComponent(raw.split('/').pop())] = true
    }
  }
  return refs
}

/**
 * 笔记里删掉（或整条删除）的图片，从本地附件目录一并删掉，
 * 否则这些文件会一直留着并被当成「笔记内容」反复上传。
 * 刚落盘不到 5 秒的文件先跳过，避免和「先存图片、再把引用写进正文」的瞬间抢时间。
 */
function pruneLocalOrphans(store) {
  try {
    const dir = ensureAttachDir()
    const refs = referencedAttachments(sanitizeNotes(store?.notes))
    const cutoff = Date.now() - 5 * 1000
    for (const name of fs.readdirSync(dir)) {
      if (!isSafeAttachName(name) || refs[name]) continue
      const file = path.join(dir, name)
      try {
        const stat = fs.statSync(file)
        if (!stat.isFile() || stat.mtimeMs > cutoff) continue
        fs.unlinkSync(file)
      } catch (err) {
        // 文件被占用或已删除时忽略，下次保存再处理
      }
    }
  } catch (err) {
    console.error('[attach] 清理本地孤儿附件失败：', err)
  }
}

/* ---------------- 窗口 ---------------- */

function createWindow() {
  const store = readStore()
  const theme = THEME_APPEARANCE[store.theme] ? store.theme : 'dark'
  const glow = store.glow !== false
  const settings = sanitizeSettings(store.settings)
  currentThemeBg = THEME_BG[theme]

  // 让系统亚克力材质跟随当前主题外观（浅色主题必须是 light）
  nativeTheme.themeSource = settings.followSystem ? 'system' : THEME_APPEARANCE[theme]
  // 首帧要用系统真实深浅色，否则「跟随系统」下会先闪一下另一套外观
  const sysAppearance = nativeTheme.shouldUseDarkColors ? 'dark' : 'light'

  const material = WINDOW_MATERIAL
  currentMaterial = material

  mainWindow = new BrowserWindow({
    width: 1180,
    height: 780,
    minWidth: 880,
    minHeight: 560,
    show: false,
    frame: false, // 无边框，由 CSS + DWM 共同实现四周倒角
    roundedCorners: true, // Windows 11 系统级圆角
    hasShadow: true,
    backgroundColor: material === 'none' ? THEME_BG[theme] : '#00000000',
    ...(material === 'none' ? {} : { backgroundMaterial: material }),
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      spellcheck: false,
      // 启动前把主题/光晕/附件目录/系统外观同步给渲染进程，避免首帧闪烁
      additionalArguments: [
        `--glass-theme=${theme}`,
        `--glass-glow=${glow ? '1' : '0'}`,
        `--glass-sysapp=${sysAppearance}`,
        `--glass-attach=${encodeURIComponent(attachBaseUrl())}`
      ]
    }
  })

  mainWindow.loadFile(path.join(__dirname, 'src', 'index.html'))

  mainWindow.once('ready-to-show', () => mainWindow.show())
  mainWindow.on('closed', () => {
    mainWindow = null
  })

  // 关闭到托盘：拦截 close，用 minimize + setSkipTaskbar 替代 hide
  mainWindow.on('close', (event) => {
    if (isQuitting || !settingsMirror.closeToTray) return
    event.preventDefault()
    hideToTray()
  })

  // 系统级 minimize（用户点击任务栏/窗口最小化按钮）：closeToTray 开启时也直接收进托盘
  mainWindow.on('minimize', (event) => {
    if (_minimizeToTrayActive) {
      _minimizeToTrayActive = false
      return
    }
    if (!settingsMirror.closeToTray || !mainWindow || mainWindow.isDestroyed()) return
    event.preventDefault()
    hideToTray()
  })

  // 隐藏后再次显示可能丢 DWM 材质，重新应用一次
  mainWindow.on('show', () => {
    if (!mainWindow || mainWindow.isDestroyed()) return
    try {
      if (currentMaterial !== 'none') mainWindow.setBackgroundMaterial(currentMaterial)
    } catch (err) {
      console.error('[material] 重新应用失败：', err)
    }
  })

  const notifyMaximized = () => {
    if (mainWindow && !mainWindow.isDestroyed()) {
      mainWindow.webContents.send('win:maximized', isMaximizedState())
    }
  }
  // 兼容系统级最大化（Win + ↑ / ↓）：只用来同步 UI 状态
  mainWindow.on('maximize', () => {
    fitToScreen = true
    notifyMaximized()
  })
  mainWindow.on('unmaximize', () => {
    fitToScreen = false
    restoreBounds = null
    notifyMaximized()
  })
  // 用户在「贴合工作区」状态下手动拖动/缩放窗口时，退出最大化外观
  mainWindow.on('resize', () => {
    if (!fitToScreen || !mainWindow || mainWindow.isDestroyed() || !fitArea) return
    const b = mainWindow.getBounds()
    if (b.width !== fitArea.width || b.height !== fitArea.height) {
      fitToScreen = false
      restoreBounds = null
      notifyMaximized()
    }
  })

  // 预览区里的链接一律交给系统浏览器打开，不在应用内跳转
  mainWindow.webContents.setWindowOpenHandler(({ url }) => {
    if (/^https?:/i.test(url)) shell.openExternal(url)
    return { action: 'deny' }
  })
  mainWindow.webContents.on('will-navigate', (event, url) => {
    if (url !== mainWindow.webContents.getURL()) {
      event.preventDefault()
      if (/^https?:/i.test(url)) shell.openExternal(url)
    }
  })
}

/* ---------------- IPC：数据 ---------------- */

ipcMain.handle('store:load', () => readStore())

ipcMain.handle('store:save', (_event, payload) => {
  try {
    writeStore(payload)
    pruneLocalOrphans(payload)
    scheduleCloudPush()
    return { ok: true, at: Date.now(), cloud: cloudStatus() }
  } catch (err) {
    console.error('[store] 写入失败：', err)
    return { ok: false, message: String((err && err.message) || err) }
  }
})

// 关窗前同步落盘，避免最后 500ms 的输入丢失
ipcMain.on('store:save-sync', (event, payload) => {
  try {
    writeStore(payload)
    pruneLocalOrphans(payload)
    scheduleCloudPush()
    event.returnValue = { ok: true }
  } catch (err) {
    event.returnValue = { ok: false, message: String((err && err.message) || err) }
  }
})

/* ---------------- IPC：账号与同步 ---------------- */

ipcMain.handle('auth:state', () => cloudStatus())

ipcMain.handle('auth:login', async (_event, payload) => {
  try {
    return await cloudLogin(payload?.server, payload?.account)
  } catch (err) {
    return { ok: false, message: String((err && err.message) || '登录失败') }
  }
})

ipcMain.handle('auth:logout', () => {
  clearTimeout(pushTimer)
  saveConfigFile({ account: '', revision: 0, pending: false })
  cloudOnline = false
  pushStatus()
  return { ok: true }
})

ipcMain.handle('sync:now', async () => {
  const res = await cloudPush(true)
  if (res.ok && mainWindow && !mainWindow.isDestroyed()) {
    mainWindow.webContents.send('attach:base', { baseUrl: attachBaseUrl() })
  }
  return { ...res, status: cloudStatus() }
})

ipcMain.handle('sync:status', () => cloudStatus())

/* ---------------- IPC：附件 ---------------- */

ipcMain.handle('attach:save', (_event, payload) => {
  try {
    const mime = typeof payload?.mime === 'string' ? payload.mime : ''
    if (!MIME_EXT[mime]) return { ok: false, message: '不支持的图片格式：' + (mime || '未知') }
    const buf = Buffer.from(payload?.bytes || [])
    if (!buf.length) return { ok: false, message: '图片内容为空' }
    if (buf.length > MAX_ATTACH_BYTES) return { ok: false, message: '图片超过 8MB 限制' }

    const name = safeAttachName(payload?.name, mime)
    const file = path.join(ensureAttachDir(), name)
    const tmp = `${file}.tmp`
    fs.writeFileSync(tmp, buf)
    fs.renameSync(tmp, file)
    // 登录状态下异步上传，失败不阻塞编辑（图片先本地可用）
    uploadAttachment(name, buf).catch((err) => {
      console.error('[attach] 上传失败：', name, err)
      cloud.pending = true
      saveConfigFile({ pending: true })
      pushStatus()
    })
    return { ok: true, name, rel: name, url: pathToFileURL(file).href, size: buf.length }
  } catch (err) {
    console.error('[attach] 保存失败：', err)
    return { ok: false, message: String((err && err.message) || err) }
  }
})

ipcMain.handle('attach:base', () => ({ baseUrl: attachBaseUrl(), dir: ensureAttachDir() }))

ipcMain.handle('attach:open-folder', () => {
  try {
    shell.openPath(ensureAttachDir())
    return { ok: true }
  } catch (err) {
    return { ok: false, message: String((err && err.message) || err) }
  }
})

ipcMain.handle('attach:list-orphans', () => {
  try {
    const dir = ensureAttachDir()
    const refs = referencedAttachments(sanitizeNotes(readStore().notes))
    const orphans = []
    let totalBytes = 0
    for (const name of fs.readdirSync(dir)) {
      if (!isSafeAttachName(name)) continue
      if (refs[name]) continue
      const stat = fs.statSync(path.join(dir, name))
      if (!stat.isFile()) continue
      orphans.push({ name, size: stat.size })
      totalBytes += stat.size
    }
    return { ok: true, orphans, totalBytes }
  } catch (err) {
    return { ok: false, orphans: [], totalBytes: 0, message: String((err && err.message) || err) }
  }
})

ipcMain.handle('attach:prune', (_event, payload) => {
  try {
    const names = Array.isArray(payload?.names) ? payload.names : []
    const dir = ensureAttachDir()
    let removed = 0
    let bytes = 0
    for (const name of names) {
      if (!isSafeAttachName(name)) continue
      const file = path.join(dir, name)
      if (!fs.existsSync(file)) continue
      bytes += fs.statSync(file).size
      fs.unlinkSync(file)
      removed++
    }
    return { ok: true, removed, bytes }
  } catch (err) {
    return { ok: false, removed: 0, bytes: 0, message: String((err && err.message) || err) }
  }
})

/* ---------------- IPC：能力探测 ---------------- */

ipcMain.handle('win:capabilities', () => ({
  platform: process.platform,
  build: winBuildNumber,
  acrylic: supportsAcrylic,
  mica: supportsAcrylic,
  natOpacity: process.platform !== 'linux',
  tray: true
}))

/* ---------------- IPC：主题 / 系统外观 ---------------- */

ipcMain.on('theme:set', (_event, payload) => {
  const appearance = payload?.appearance === 'light' ? 'light' : 'dark'
  const follow = payload?.follow === true
  // 跟随系统时必须把 themeSource 设回 system，否则系统事件不会改变 shouldUseDarkColors
  nativeTheme.themeSource = follow ? 'system' : appearance
  if (typeof payload?.bg === 'string') currentThemeBg = payload.bg
  if (mainWindow && !mainWindow.isDestroyed() && currentMaterial === 'none') {
    mainWindow.setBackgroundColor(currentThemeBg)
  }
})

nativeTheme.on('updated', () => {
  const appearance = nativeTheme.shouldUseDarkColors ? 'dark' : 'light'
  if (appearance === lastSysAppearance) return
  lastSysAppearance = appearance
  if (mainWindow && !mainWindow.isDestroyed()) {
    mainWindow.webContents.send('sys:appearance', { appearance })
  }
})

/* ---------------- 托盘 / 全局快捷键 ---------------- */

function showMainWindow() {
  if (!mainWindow || mainWindow.isDestroyed()) {
    createWindow()
    return
  }
  const wasMinimized = mainWindow.isMinimized()
  const wasHidden = !mainWindow.isVisible()

  // closeToTray 用 minimize + setSkipTaskbar 替代 hide
  if (mainWindow.isMinimized()) mainWindow.restore()
  if (settingsMirror.closeToTray) mainWindow.setSkipTaskbar(false)
  if (!mainWindow.isVisible()) mainWindow.show()
  mainWindow.focus()

  // backgroundMaterial + 多层 backdrop-filter 的窗口在 minimize → restore 后，
  // DWM 有时不会立即恢复合成，通过一次 1 像素 bounds 抖动强制重合成
  if (wasMinimized) {
    const bounds = mainWindow.getBounds()
    setTimeout(() => {
      if (!mainWindow || mainWindow.isDestroyed()) return
      mainWindow.setBounds({ ...bounds, x: bounds.x + 1 })
      setTimeout(() => {
        if (!mainWindow || mainWindow.isDestroyed()) return
        mainWindow.setBounds(bounds)
      }, 30)
    }, 0)
  }
}

function quickNote() {
  if (!mainWindow || mainWindow.isDestroyed()) return
  showMainWindow()
  mainWindow.webContents.send('app:quick-note', { focus: settingsMirror.quickNoteFocus })
}

/** closeToTray：用系统级 minimize 替代 hide，彻底绕开 hide/show 让 Chromium compositor 死锁的问题 */
let _minimizeToTrayActive = false
function hideToTray() {
  if (!mainWindow || mainWindow.isDestroyed()) return
  _minimizeToTrayActive = true
  if (mainWindow.isMinimized()) mainWindow.restore()
  mainWindow.setSkipTaskbar(true)
  mainWindow.minimize()
}

function quitApp() {
  isQuitting = true
  app.quit()
}

function trayMenu() {
  return Menu.buildFromTemplate([
    { label: '显示主窗口', click: showMainWindow },
    { label: '快速记一笔', click: quickNote },
    { type: 'separator' },
    {
      label: '关闭时最小化到托盘',
      type: 'checkbox',
      checked: settingsMirror.closeToTray,
      // 交给渲染进程翻转设置（它才是 store 的唯一写入方），再同步回来
      click: () => {
        if (mainWindow && !mainWindow.isDestroyed()) {
          mainWindow.webContents.send('tray:toggle-close-to-tray')
        }
      }
    },
    { type: 'separator' },
    { label: '退出星页', click: quitApp }
  ])
}

function syncTray() {
  if (settingsMirror.tray) {
    if (!tray) {
      tray = new Tray(nativeImage.createFromDataURL('data:image/png;base64,' + TRAY_ICON_PNG))
      tray.setToolTip('星页')
      tray.on('click', showMainWindow)
    }
    tray.setContextMenu(trayMenu())
  } else if (tray) {
    tray.destroy()
    tray = null
  }
}

/** 注册全局快捷键；返回是否注册成功（被其他程序占用时 register 会返回 false） */
function registerQuickKey(accelerator) {
  globalShortcut.unregisterAll()
  registeredQuickKey = null
  const accel = typeof accelerator === 'string' ? accelerator.trim() : ''
  if (!accel) return { ok: true, registered: false }
  let ok = false
  try {
    ok = globalShortcut.register(accel, quickNote)
  } catch (err) {
    ok = false
  }
  if (ok) registeredQuickKey = accel
  return { ok: true, registered: ok, accelerator: accel }
}

ipcMain.on('win:hide', () => hideWindowSafely())
ipcMain.on('app:quit', () => quitApp())

ipcMain.on('settings:sync', (_event, payload) => {
  const next = sanitizeSettings(payload)
  const keyChanged = next.quickKey !== settingsMirror.quickKey
  const trayChanged = next.tray !== settingsMirror.tray
  const closeChanged = next.closeToTray !== settingsMirror.closeToTray
  settingsMirror = next
  if (keyChanged) registerQuickKey(next.quickKey)
  if (trayChanged || closeChanged) syncTray()
})

ipcMain.handle('shortcut:set', (_event, payload) => {
  const accel = typeof payload?.accelerator === 'string' ? payload.accelerator.trim().slice(0, 48) : ''
  settingsMirror.quickKey = accel || DEFAULT_SETTINGS.quickKey
  return registerQuickKey(settingsMirror.quickKey)
})

ipcMain.handle('shortcut:get', () => ({ accelerator: registeredQuickKey }))

ipcMain.handle('tray:set', (_event, payload) => {
  settingsMirror.tray = payload?.on === true
  syncTray()
  return { ok: true, tray: !!tray }
})

/* ---------------- IPC：窗口控制 ---------------- */

ipcMain.on('win:minimize', () => mainWindow?.minimize())
ipcMain.on('win:close', () => mainWindow?.close())

function isMaximizedState() {
  if (!mainWindow || mainWindow.isDestroyed()) return false
  return fitToScreen || mainWindow.isMaximized()
}

/* 自实现最大化：直接把窗口贴合当前显示器的工作区。
   比 win.maximize() 可靠——后者在「无边框 + backgroundMaterial」的窗口上
   会出现状态已最大化、但窗口边界没更新（画面停在左上角一小块）的情况。 */
function toggleFitToScreen() {
  if (!mainWindow || mainWindow.isDestroyed()) return false
  if (isMaximizedState()) {
    fitToScreen = false
    if (mainWindow.isMaximized()) mainWindow.unmaximize()
    if (restoreBounds) mainWindow.setBounds(restoreBounds)
    fitArea = null
    restoreBounds = null
    return false
  }
  const area = screen.getDisplayMatching(mainWindow.getBounds()).workArea
  restoreBounds = mainWindow.getBounds()
  fitArea = { width: area.width, height: area.height }
  fitToScreen = true
  mainWindow.setBounds(area)
  return true
}

ipcMain.handle('win:toggle-maximize', () => toggleFitToScreen())
ipcMain.handle('win:is-maximized', () => isMaximizedState())

if (!app.requestSingleInstanceLock()) {
  app.quit()
} else {
  app.on('second-instance', () => {
    if (mainWindow) showMainWindow()
  })

  app.whenReady().then(() => {
    app.setAppUserModelId('com.starpage.app')
    migrateLegacyUserData()
    migrateRootStore()
    cloud = readConfigFile()
    // 渲染进程加载前先按 store 恢复托盘与全局快捷键
    settingsMirror = sanitizeSettings(readStore().settings)
    createWindow()
    syncTray()
    registerQuickKey(settingsMirror.quickKey)
    // 已登录时定期探测服务器，掉线/恢复都会推给界面
    if (cloud.account) {
      checkHealth()
      healthTimer = setInterval(checkHealth, 15000)
    }

    app.on('activate', () => {
      if (BrowserWindow.getAllWindows().length === 0) createWindow()
    })
  })

  app.on('window-all-closed', () => {
    if (process.platform !== 'darwin') app.quit()
  })

  // 关闭被 preventDefault 后渲染侧 beforeunload 不再触发，这一标记同时覆盖托盘退出、
  // Ctrl+Q、系统关机等所有退出路径，保证 close 拦截只在「隐藏到托盘」时生效
  app.on('before-quit', () => {
    isQuitting = true
  })

  app.on('will-quit', () => {
    globalShortcut.unregisterAll()
    if (tray) {
      tray.destroy()
      tray = null
    }
  })
}
