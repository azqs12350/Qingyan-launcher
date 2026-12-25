'use strict'

/* ==========================================================================
   星页 服务端 —— 零第三方依赖的 Node.js HTTP 服务
   · 账号免密：首次登录自动创建用户空间
   · 每个账号一个 JSON 存储 + 独立附件目录
   · 客户端为唯一写入方，服务端只做校验、版本号与持久化
   · 增量接口（/api/notes）：按笔记粒度合并推送与拉取，老接口 /api/store 保留兼容
   启动：node server.js [端口]      默认 8787
   ========================================================================== */

const http = require('http')
const fs = require('fs')
const path = require('path')
const { URL } = require('url')

const PORT = Number(process.env.PORT || process.argv[2] || 8787)
const HOST = process.env.HOST || '0.0.0.0'

const DATA_DIR = path.join(__dirname, 'data')
const USER_DIR = path.join(DATA_DIR, 'users')
const ATTACH_DIR = path.join(DATA_DIR, 'attachments')
fs.mkdirSync(USER_DIR, { recursive: true })
fs.mkdirSync(ATTACH_DIR, { recursive: true })

const MAX_STORE_BYTES = 16 * 1024 * 1024
const MAX_ATTACH_BYTES = 8 * 1024 * 1024
const ACCOUNT_RE = /^[\w\u4e00-\u9fa5-]{2,32}$/
const ATTACH_NAME_RE = /^[\w.-]+$/

/* ---------------- 工具 ---------------- */

function sendJSON(res, code, obj) {
  const body = Buffer.from(JSON.stringify(obj))
  res.writeHead(code, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': body.length,
    'Cache-Control': 'no-store',
    'Access-Control-Allow-Origin': '*',
    'Access-Control-Allow-Headers': 'Content-Type, X-Account',
    'Access-Control-Allow-Methods': 'GET, POST, PUT, OPTIONS'
  })
  res.end(body)
}

function readBody(req, limit) {
  return new Promise((resolve, reject) => {
    const chunks = []
    let size = 0
    req.on('data', (chunk) => {
      size += chunk.length
      if (size > limit) {
        reject(new Error('请求体超过限制'))
        req.destroy()
        return
      }
      chunks.push(chunk)
    })
    req.on('end', () => resolve(Buffer.concat(chunks)))
    req.on('error', reject)
  })
}

function validAccount(raw) {
  let account = String(raw || '').trim()
  // HTTP 头里不能直接放非 ASCII（安卓端会把中文账号做百分号编码放进 X-Account），这里先还原再校验
  if (/%[0-9a-fA-F]{2}/.test(account)) {
    try { account = decodeURIComponent(account) } catch (err) {}
  }
  return ACCOUNT_RE.test(account) ? account : null
}

function userFile(account) {
  return path.join(USER_DIR, encodeURIComponent(account) + '.json')
}

function attachDirOf(account) {
  const dir = path.join(ATTACH_DIR, encodeURIComponent(account))
  fs.mkdirSync(dir, { recursive: true })
  return dir
}

const ATTACH_GRACE_MS = 24 * 60 * 60 * 1000 // 新上传附件的保护宽限，与客户端本地清理的 24h 对齐

/**
 * 从全量笔记正文里解析仍在引用的附件名。
 * 规则与桌面端 referencedAttachments 一致：取 markdown ](name) 里的文件名部分。
 */
function collectAttachRefs(store) {
  const refs = {}
  const notes = store && Array.isArray(store.notes) ? store.notes : []
  for (const note of notes) {
    const text = note && typeof note.content === 'string' ? note.content : ''
    const re = /\]\(([^)\s]+)\)/g
    let m
    while ((m = re.exec(text))) {
      let name = m[1]
      const cut = name.search(/[?#]/)
      if (cut !== -1) name = name.slice(0, cut)
      const slash = name.lastIndexOf('/')
      if (slash !== -1) name = name.slice(slash + 1)
      try { name = decodeURIComponent(name) } catch (err) {}
      if (ATTACH_NAME_RE.test(name) && !name.includes('..')) refs[name] = true
    }
  }
  return refs
}

/**
 * 删除该账号下已不再被任何笔记引用的图片。
 * 以服务端自己保存的全量笔记为准计算引用（不再只信单个客户端带来的名单——没拉到
 * 最新数据的设备会把别的设备刚上传的图片误删）；客户端附带的名单只作为并集保护。
 * 刚落盘不到 24 小时的附件先跳过，给还没推上来的新笔记留足上传时间。
 */
function pruneAttachments(account, store, extraKeepNames) {
  const keep = collectAttachRefs(store)
  if (Array.isArray(extraKeepNames)) {
    for (const name of extraKeepNames) {
      if (typeof name === 'string' && ATTACH_NAME_RE.test(name) && !name.includes('..')) keep[name] = true
    }
  }
  const dir = attachDirOf(account)
  const cutoff = Date.now() - ATTACH_GRACE_MS
  let pruned = 0
  for (const name of fs.readdirSync(dir)) {
    if (!ATTACH_NAME_RE.test(name) || name.includes('..') || keep[name]) continue
    const file = path.join(dir, name)
    try {
      const stat = fs.statSync(file)
      if (!stat.isFile() || stat.mtimeMs > cutoff) continue
      fs.unlinkSync(file)
      pruned++
    } catch (err) {
      // 文件刚好被删或被占用时忽略，下次同步再处理
    }
  }
  return pruned
}

function readUser(account) {
  try {
    const raw = fs.readFileSync(userFile(account), 'utf8')
    const parsed = JSON.parse(raw)
    if (parsed && typeof parsed === 'object') return parsed
  } catch (err) {
    if (err && err.code !== 'ENOENT') console.error('[user] 读取失败：', account, err.message)
  }
  return null
}

function writeUser(account, user) {
  const file = userFile(account)
  const tmp = `${file}.tmp`
  fs.writeFileSync(tmp, JSON.stringify(user), 'utf8')
  fs.renameSync(tmp, file)
}

function blankStore() {
  return {
    notes: [],
    activeId: null,
    mode: 'split',
    theme: 'dark',
    glow: true,
    themeBg: '#14161c',
    settings: {},
    view: {}
  }
}

function ensureUser(account) {
  let user = readUser(account)
  if (user) return user
  const now = Date.now()
  user = { account, createdAt: now, updatedAt: now, revision: 1, store: blankStore() }
  writeUser(account, user)
  console.log('[user] 新建账号：' + account)
  return user
}

/* ---------------- 增量同步的状态 ----------------
   noteRevs：每条笔记最后一次变更所在的版本号
   deleted ：已删除笔记的墓碑（id → 版本号），用来把删除同步到别的设备
   metaRev ：布局/主题/视图等整库元信息的版本号
   首次读到的老数据没有这些字段，按「版本 0」补齐，不影响既有内容。 */

const TOMBSTONE_KEEP = 200

function ensureNoteState(user) {
  if (!user.store || typeof user.store !== 'object' || Array.isArray(user.store)) user.store = blankStore()
  if (!Array.isArray(user.store.notes)) user.store.notes = []
  if (!user.noteRevs || typeof user.noteRevs !== 'object' || Array.isArray(user.noteRevs)) {
    user.noteRevs = {}
    for (const note of user.store.notes) {
      if (note && typeof note.id === 'string') user.noteRevs[note.id] = 0
    }
  }
  if (!user.deleted || typeof user.deleted !== 'object' || Array.isArray(user.deleted)) user.deleted = {}
  if (typeof user.metaRev !== 'number') user.metaRev = 0
  return user
}

function validNoteId(raw) {
  // 与客户端 validNoteId 对齐：只禁空串、超长与控制字符（id 不参与服务端文件名，无路径风险）
  if (typeof raw !== 'string' || !raw.length || raw.length > 200) return null
  return /[\u0000-\u001f\u007f]/.test(raw) ? null : raw
}

/** 墓碑只保留最近的若干条，避免无限增长 */
function trimTombstones(user) {
  const revs = Object.keys(user.deleted)
  if (revs.length <= TOMBSTONE_KEEP) return
  const sorted = revs.sort((a, b) => user.deleted[a] - user.deleted[b])
  for (const id of sorted.slice(0, revs.length - TOMBSTONE_KEEP)) delete user.deleted[id]
}

const META_KEYS = ['activeId', 'mode', 'theme', 'glow', 'themeBg', 'settings', 'view']

function pickMeta(store) {
  const meta = {}
  for (const key of META_KEYS) {
    if (Object.prototype.hasOwnProperty.call(store, key)) meta[key] = store[key]
  }
  return meta
}

function applyMeta(store, meta) {
  if (!meta || typeof meta !== 'object' || Array.isArray(meta)) return false
  // 只有值真的变了才返回 true：客户端每次推送都会带 meta，不能因此无谓地抬 metaRev
  let changed = false
  for (const key of META_KEYS) {
    if (!Object.prototype.hasOwnProperty.call(meta, key)) continue
    if (JSON.stringify(store[key]) !== JSON.stringify(meta[key])) {
      store[key] = meta[key]
      changed = true
    }
  }
  return changed
}

/* ---------------- 路由 ---------------- */

async function handle(req, res) {
  const url = new URL(req.url, 'http://localhost')
  const pathname = url.pathname

  if (req.method === 'OPTIONS') return sendJSON(res, 204, {})

  if (pathname === '/api/health') {
    return sendJSON(res, 200, { ok: true, app: 'starpage', time: Date.now() })
  }

  if (pathname === '/api/login' && req.method === 'POST') {
    const body = await readBody(req, 4096)
    let account = null
    try { account = validAccount(JSON.parse(body.toString('utf8')).account) } catch (err) { account = null }
    if (!account) return sendJSON(res, 400, { ok: false, message: '账号需为 2~32 位汉字、字母、数字、下划线或短横线' })
    const user = ensureUser(account)
    return sendJSON(res, 200, { ok: true, account, revision: user.revision, updatedAt: user.updatedAt, store: user.store })
  }

  const accountParam = validAccount(req.headers['x-account'] || url.searchParams.get('account'))
  if (!accountParam) return sendJSON(res, 401, { ok: false, message: '缺少或非法的账号' })

  if (pathname === '/api/store' && req.method === 'GET') {
    const user = ensureUser(accountParam)
    return sendJSON(res, 200, { ok: true, account: user.account, revision: user.revision, updatedAt: user.updatedAt, store: user.store })
  }

  if (pathname === '/api/store' && req.method === 'PUT') {
    const body = await readBody(req, MAX_STORE_BYTES)
    let payload = null
    try { payload = JSON.parse(body.toString('utf8')) } catch (err) { payload = null }
    if (!payload || typeof payload.store !== 'object' || Array.isArray(payload.store)) {
      return sendJSON(res, 400, { ok: false, message: 'store 必须是一个对象' })
    }
    const user = ensureNoteState(ensureUser(accountParam))
    const base = Number(payload.baseRevision)
    const force = payload.force === true
    if (!force && Number.isFinite(base) && base !== user.revision) {
      return sendJSON(res, 409, { ok: false, conflict: true, revision: user.revision, store: user.store, message: '服务器已有更新的版本' })
    }
    user.store = payload.store
    user.revision = Number(user.revision || 0) + 1
    user.updatedAt = Date.now()
    // 整库覆盖后，所有笔记都算这个版本的变更
    user.noteRevs = {}
    for (const note of user.store.notes) {
      if (note && validNoteId(note.id)) user.noteRevs[note.id] = user.revision
    }
    user.deleted = {}
    user.metaRev = user.revision
    writeUser(accountParam, user)
    // 清理不再被任何笔记引用的旧图（引用名单由服务端按全量笔记计算）
    const pruned = pruneAttachments(accountParam, user.store, payload.attachments)
    return sendJSON(res, 200, { ok: true, revision: user.revision, updatedAt: user.updatedAt, pruned })
  }

  /* ---------------- 增量接口 ---------------- */

  // 拉取自 since 版本以来变化的笔记 / 墓碑 / 元信息
  if (pathname === '/api/notes' && req.method === 'GET') {
    const user = ensureNoteState(ensureUser(accountParam))
    const raw = Number(url.searchParams.get('since') || 0)
    const from = Number.isFinite(raw) && raw > 0 ? raw : 0
    const notes = user.store.notes.filter(
      (note) => note && validNoteId(note.id) && (user.noteRevs[note.id] || 0) > from
    )
    const deleted = Object.keys(user.deleted).filter((id) => user.deleted[id] > from)
    const meta = user.metaRev > from ? pickMeta(user.store) : null
    return sendJSON(res, 200, {
      ok: true,
      revision: user.revision,
      notes,
      deleted,
      meta,
      complete: from === 0
    })
  }

  // 只提交本机改动过的笔记 + 删除名单 + 元信息，服务端按 id 合并
  if (pathname === '/api/notes' && req.method === 'PUT') {
    const body = await readBody(req, MAX_STORE_BYTES)
    let payload = null
    try { payload = JSON.parse(body.toString('utf8')) } catch (err) { payload = null }
    if (!payload || typeof payload !== 'object' || Array.isArray(payload)) {
      return sendJSON(res, 400, { ok: false, message: '请求体必须是一个对象' })
    }
    const user = ensureNoteState(ensureUser(accountParam))
    const base = Number(payload.baseRevision)
    const force = payload.force === true
    if (!force && Number.isFinite(base) && base !== user.revision) {
      return sendJSON(res, 409, {
        ok: false,
        conflict: true,
        revision: user.revision,
        message: '服务器已有更新的版本'
      })
    }

    const incoming = Array.isArray(payload.notes) ? payload.notes : []
    for (const note of incoming) {
      if (!note || !validNoteId(note.id)) {
        return sendJSON(res, 400, { ok: false, message: '笔记 id 非法' })
      }
    }

    const newRev = Number(user.revision || 0) + 1

    // 先应用删除，再写入变更：同一次请求里删除优先
    const deleted = Array.isArray(payload.deleted) ? payload.deleted : []
    const removed = new Set()
    for (const raw of deleted) {
      const id = validNoteId(raw)
      if (!id) continue
      removed.add(id)
      user.noteRevs[id] = newRev
      user.deleted[id] = newRev
    }

    const map = new Map()
    for (const note of user.store.notes) {
      if (note && validNoteId(note.id) && !removed.has(note.id)) map.set(note.id, note)
    }
    for (const note of incoming) {
      if (removed.has(note.id)) continue
      map.set(note.id, note)
      user.noteRevs[note.id] = newRev
      delete user.deleted[note.id]
    }
    user.store.notes = Array.from(map.values())

    if (applyMeta(user.store, payload.meta)) user.metaRev = newRev

    user.revision = newRev
    user.updatedAt = Date.now()
    trimTombstones(user)
    writeUser(accountParam, user)

    const pruned = pruneAttachments(accountParam, user.store, payload.attachments)
    return sendJSON(res, 200, { ok: true, revision: user.revision, updatedAt: user.updatedAt, pruned })
  }

  if (pathname === '/api/attachments' && req.method === 'GET') {
    const dir = attachDirOf(accountParam)
    const names = fs.readdirSync(dir).filter((n) => ATTACH_NAME_RE.test(n) && !n.includes('..'))
    return sendJSON(res, 200, { ok: true, names })
  }

  if (pathname === '/api/attachment' && req.method === 'POST') {
    const name = String(url.searchParams.get('name') || '')
    if (!ATTACH_NAME_RE.test(name) || name.includes('..')) {
      return sendJSON(res, 400, { ok: false, message: '非法的附件名' })
    }
    const buf = await readBody(req, MAX_ATTACH_BYTES)
    if (!buf.length) return sendJSON(res, 400, { ok: false, message: '附件内容为空' })
    const dir = attachDirOf(accountParam)
    const file = path.join(dir, name)
    const tmp = `${file}.tmp`
    fs.writeFileSync(tmp, buf)
    fs.renameSync(tmp, file)
    return sendJSON(res, 200, { ok: true, name, size: buf.length })
  }

  if (pathname === '/api/attachment' && req.method === 'GET') {
    const name = String(url.searchParams.get('name') || '')
    if (!ATTACH_NAME_RE.test(name) || name.includes('..')) {
      return sendJSON(res, 400, { ok: false, message: '非法的附件名' })
    }
    const file = path.join(attachDirOf(accountParam), name)
    if (!fs.existsSync(file)) return sendJSON(res, 404, { ok: false, message: '附件不存在' })
    const buf = fs.readFileSync(file)
    res.writeHead(200, {
      'Content-Type': 'application/octet-stream',
      'Content-Length': buf.length,
      'Cache-Control': 'no-store',
      'Access-Control-Allow-Origin': '*'
    })
    return res.end(buf)
  }

  if (pathname === '/' || pathname === '/index.html') {
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=utf-8' })
    return res.end('星页服务端已运行。接口：/api/health /api/login /api/store /api/attachment(s)')
  }

  return sendJSON(res, 404, { ok: false, message: '未知接口：' + pathname })
}

const server = http.createServer((req, res) => {
  handle(req, res).catch((err) => {
    console.error('[server] 处理失败：', err)
    try { sendJSON(res, 500, { ok: false, message: String((err && err.message) || err) }) } catch (e) {}
  })
})

server.listen(PORT, HOST, () => {
  console.log('星页服务端已启动：http://' + HOST + ':' + PORT)
  console.log('数据目录：' + DATA_DIR)
})
