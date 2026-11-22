'use strict';

const $ = (sel) => document.querySelector(sel);
const logBox = $('#logBox');
const BROWSER = 'chrome';  // 固定 Chrome（Edge v20 加密无法解密，Firefox 不支持）

// ---------- 图片过滤阈值：默认宽 >340、高 >185；内联可改，鼠标离开即生效 ----------
const IMG_LIMIT_KEY = 'imgLimitWH';
const IMG_LIMIT_DEFAULT = { w: 340, h: 185 };
let imgLimitSaved = null;   // 上次已保存的阈值，用于避免重复提示

function clampImgLimit(el, dft) {
  if (!el) return dft;
  let v = parseInt(el.value, 10);
  if (!isFinite(v) || v < 1) v = dft;
  if (v > 20000) v = 20000;
  return v;
}

function readImgLimit() {
  return { w: clampImgLimit($('#imgMinW'), IMG_LIMIT_DEFAULT.w),
           h: clampImgLimit($('#imgMinH'), IMG_LIMIT_DEFAULT.h) };
}

// 鼠标离开输入框时立即落定：纠正非法值、记住选择，下一次开始下载时随任务带出
function saveImgLimit(announce) {
  const wEl = $('#imgMinW'), hEl = $('#imgMinH');
  if (!wEl || !hEl) return IMG_LIMIT_DEFAULT;
  const lim = readImgLimit();
  if (wEl.value !== String(lim.w)) wEl.value = lim.w;
  if (hEl.value !== String(lim.h)) hEl.value = lim.h;
  const changed = !imgLimitSaved || imgLimitSaved.w !== lim.w || imgLimitSaved.h !== lim.h;
  imgLimitSaved = lim;
  try { localStorage.setItem(IMG_LIMIT_KEY, JSON.stringify(lim)); } catch (e) {}
  if (announce && changed) log(`🖼 图片过滤已更新：只保留 宽 > ${lim.w}px、高 > ${lim.h}px（已保存，下次开始下载生效）`, 'dim');
  return lim;
}

(function initImgLimit() {
  const wEl = $('#imgMinW'), hEl = $('#imgMinH');
  if (!wEl || !hEl) return;
  try {
    const saved = JSON.parse(localStorage.getItem(IMG_LIMIT_KEY) || 'null');
    if (saved && saved.w >= 1) wEl.value = saved.w;
    if (saved && saved.h >= 1) hEl.value = saved.h;
  } catch (e) {}
  imgLimitSaved = readImgLimit();
  [wEl, hEl].forEach((el) => {
    el.addEventListener('blur', () => saveImgLimit(true));
    el.addEventListener('keydown', (e) => { if (e.key === 'Enter') el.blur(); });
  });
})();

function log(text, kind) {
  const span = document.createElement('div');
  span.textContent = text;
  if (kind) span.className = kind;
  logBox.appendChild(span);
  logBox.scrollTop = logBox.scrollHeight;
}

// Cookie 扫描缓存：测试导入后保存，预检时直接用
let lastScanResult = null;   // { browser, result: {...}, ts }

// ---------- 启动自检 ----------
// 时间友好显示
function _timeAgo(unix) {
  if (!unix) return '';
  const diff = Math.floor(Date.now() / 1000 - unix);
  if (diff < 60) return '刚刚';
  if (diff < 3600) return `${Math.floor(diff / 60)}分钟前`;
  if (diff < 86400) return `${Math.floor(diff / 3600)}小时前`;
  if (diff < 7 * 86400) return `${Math.floor(diff / 86400)}天前`;
  return new Date(unix * 1000).toLocaleDateString();
}
function _timeLeft(unix) {
  if (!unix) return '未知';
  const diff = unix - Math.floor(Date.now() / 1000);
  if (diff <= 0) return '已过期';
  if (diff < 86400) return `${Math.floor(diff / 3600)}小时后过期`;
  if (diff < 30 * 86400) return `${Math.floor(diff / 86400)}天后过期`;
  return '长期有效';
}
function setCookieStatus(cache, platform) {
  const el = $('#cookieStatus');
  if (!cache || !cache.hasLogin) {
    el.textContent = cache ? `⚠️  ${cache.ok}/${cache.total} 解开但无登录态` : '🟡 未导入';
    el.className = 'cookie-status warn';
    return;
  }
  const ago = _timeAgo(cache.importedAt);
  // 按平台取专属过期时间，fallback 到全局
  const byPlat = cache.earliestExpiresByPlatform || {};
  const expiresUnix = (platform && byPlat[platform]) || cache.earliestExpires;
  const left = _timeLeft(expiresUnix);
  const remaining = expiresUnix - Math.floor(Date.now() / 1000);
  let cls = 'cookie-status ok';
  let icon = '🟢';
  if (remaining > 0 && remaining < 7 * 86400) { cls = 'cookie-status warn'; icon = '🟡'; }
  else if (remaining <= 0) { cls = 'cookie-status fail'; icon = '🔴'; }
  el.textContent = `${icon}  ${ago} · ${left}`;
  el.className = cls;
}

// ---------- 启动自检 ----------
(async () => {
  try {
    const s = await window.api.status();
    $('#statusYtdlp').textContent = s.ytdlp ? `✅ yt-dlp ${s.ytdlp}` : '❌ yt-dlp';
    $('#statusYtdlp').className = 'status-chip ' + (s.ytdlp ? 'ok' : 'fail');
    $('#statusFfmpeg').textContent = s.ffmpeg ? '✅ ffmpeg' : '❌ ffmpeg';
    $('#statusFfmpeg').className = 'status-chip ' + (s.ffmpeg ? 'ok' : 'fail');
    $('#outDir').value = s.downloadsDir;
    log('==================================================', 'dim');
    log(`yt-dlp: ${s.ytdlp || 'MISSING'}`, s.ytdlp ? 'ok' : 'fail');
    log(`ffmpeg: ${s.ffmpeg || 'MISSING'}`, s.ffmpeg ? 'ok' : 'fail');
    log(`默认下载目录: ${s.downloadsDir}`);

    // 恢复 cookie 缓存
    if (s.cookieCache) {
      const cc = s.cookieCache;
      setCookieStatus(cc, CURRENT_PLATFORM);
      if (cc.hasLogin) {
        lastScanResult = { browser: BROWSER, result: cc, ts: Date.now() };
        log(`🟢 Cookie 已导入 · ${_timeAgo(cc.importedAt)} · ${_timeLeft(cc.earliestExpires)}`, 'ok');
        const ls = cc.loginStatus || {};
        const plats = [];
        if (ls.bilibili) plats.push('B站');
        if (ls.douyin) plats.push('抖音');
        if (ls.kuaishou) plats.push('快手');
        if (ls.xiaohongshu) plats.push('小红书');
        log(`   登录平台: ${plats.join('/') || '无'}`, 'dim');
      } else {
        log('🟡 上次扫描未检测到登录 Cookie', 'warn');
      }
    } else {
      setCookieStatus(null, null);
      log('🟡 未检测到 Cookie，请点击「🍪 导入Cookie」', 'warn');
    }
    log('==================================================', 'dim');
  } catch (e) {
    $('#statusYtdlp').textContent = '❌ 异常';
    $('#statusFfmpeg').textContent = '❌ 异常';
  }

  // 初始化平台默认 placeholder + hint
  const initMeta = PLATFORM_META[CURRENT_PLATFORM];
  $('#urlInput').placeholder = initMeta.placeholder;
  $('.hint-line').textContent = initMeta.hint;
})();

// ---------- 窗口控制 ----------
$('#btnMin').onclick = () => window.api.minimize();
$('#btnMax').onclick = () => window.api.maximize();
$('#btnClose').onclick = () => window.api.close();
$('#btnOpenDir').onclick = () => window.api.openPath($('#outDir').value);
$('#btnOpenDir2').onclick = () => window.api.openPath($('#outDir').value);
$('#btnPickDir').onclick = async () => {
  const d = await window.api.pickDir();
  if (d) $('#outDir').value = d;
};

// ---------- Tab 切换 ----------
let CURRENT_PLATFORM = 'bilibili';
const PLATFORM_META = {
  bilibili: {
    label: 'B站',
    color: '#ff7aa2',
    placeholder: '粘贴 B站链接，每行一个\n示例：https://www.bilibili.com/video/BV1X54b6zELM',
    hint: '💡 B站 1080p60/4K 需大会员，导入 Cookie 可下载 1080p 免费画质',
  },
  douyin: {
    label: '抖音',
    color: '#25f4ee',
    placeholder: '粘贴抖音链接，每行一个\n示例：https://www.douyin.com/video/7487123456789',
    hint: '💡 抖音需登录 Cookie 才能下载无水印视频',
  },
  kuaishou: {
    label: '快手',
    color: '#ff6a00',
    placeholder: '粘贴快手链接，每行一个\n示例：https://www.kuaishou.com/short-video/3xxxxxxxx',
    hint: '💡 快手需登录 Cookie 才能下载，链接格式 /short-video/{id}',
  },
  xiaohongshu: {
    label: '小红书',
    color: '#fe2c55',
    placeholder: '粘贴小红书笔记链接，每行一个\n示例：https://www.xiaohongshu.com/explore/65abcdef123456',
    hint: '💡 小红书需登录 Cookie，支持视频笔记和图文笔记',
  },
  web: {
    label: '网页抓取',
    color: '#00e5a0',
    placeholder: '粘贴任意网页网址，扫描页面内所有视频\n示例：https://v.qq.com/x/cover/xxx.html',
    hint: '💐 通用抓取：扫描页面 video 标签、iframe、CDN 视频请求，无需登录',
  },
};

document.querySelectorAll('.seg-btn').forEach(b => {
  b.onclick = () => {
    const tab = b.dataset.tab;
    if (tab === CURRENT_PLATFORM) return;
    CURRENT_PLATFORM = tab;
    document.querySelectorAll('.seg-btn').forEach(x => x.classList.remove('is-active'));
    b.classList.add('is-active');
    const meta = PLATFORM_META[tab];
    $('#urlInput').placeholder = meta.placeholder;
    $('.hint-line').textContent = meta.hint;
    // 平台主题色
    document.documentElement.style.setProperty('--accent-color', meta.color);
    log(`🎯 切换到 ${meta.label}`, 'dim');
    // 刷新 cookie 状态 chip（按平台显示专属过期时间）
    if (lastScanResult) {
      setCookieStatus(lastScanResult.result, tab);
    }
  };
});

// ---------- Cookie 测试 ----------
let downloading = false;
$('#btnTestCookie').onclick = async () => {
  if (!confirm('为避免 Cookie 数据库被锁定，需要先关闭所有 Chrome 浏览器窗口。是否继续？')) return;

  $('#cookieStatus').textContent = '正在关闭 Chrome...';
  $('#cookieStatus').className = 'cookie-status';
  log('测试 Cookie: 关闭 Chrome 浏览器...', 'dim');

  const killed = await window.api.killBrowser(BROWSER);
  log(`已关闭 ${killed} 个进程`, 'ok');

  $('#cookieStatus').textContent = '扫描 Cookie 中...';
  const { result, error } = await window.api.scanCookies(BROWSER);

  if (error) {
    $('#cookieStatus').textContent = '❌ 读取失败';
    $('#cookieStatus').className = 'cookie-status fail';
    log(`Cookie 扫描失败: ${error}`, 'fail');
    return;
  }

  // 确保有时间戳字段（scan_browser 已填，但保险起见）
  if (!result.importedAt) result.importedAt = Math.floor(Date.now() / 1000);
  setCookieStatus(result, CURRENT_PLATFORM);

  const { total, ok, fail, highValue, hasLogin, loginStatus } = result;
  log(`Cookie 扫描: ${ok}/${total} 成功 · ${hasLogin ? '含登录态' : '无登录态'}`, hasLogin ? 'ok' : (ok > 0 ? 'warn' : 'fail'));
  if (loginStatus) {
    const parts = [];
    const pairs = [
      ['bilibili', 'B站'], ['douyin', '抖音'], ['kuaishou', '快手'], ['xiaohongshu', '小红书'],
    ];
    for (const [key, label] of pairs) {
      parts.push(loginStatus[key] ? `✅ ${label}已登录` : `❌ ${label}未登录`);
    }
    log('  ' + parts.join('  '), hasLogin ? 'ok' : 'warn');
  }
  if (result.earliestExpires) {
    log(`  最早过期: ${_timeLeft(result.earliestExpires)}`, 'dim');
  }
  if (highValue.length > 0) {
    log('  🎯 高价值 Cookie:', 'dim');
    highValue.slice(0, 8).forEach(h => {
      log(`     [${h.platform}] ${h.domain} → ${h.name} = ${h.value}`, 'ok');
    });
  }

  showCookieReport(BROWSER, result);

  if (hasLogin) {
    lastScanResult = { browser: BROWSER, result, ts: Date.now() };
    log('⚡ Cookie 已保存，开始下载时将自动使用', 'ok');
  } else if (ok > 0) {
    lastScanResult = { browser: BROWSER, result, ts: Date.now() };
  }
};

// ---------- Cookie 报告弹窗 ----------
function showCookieReport(browser, result) {
  const mask = $('#modalMask');
  const icon = $('#modalIcon');
  const sub = $('#modalSub');
  const body = $('#modalBody');

  const ok = result.ok, fail = result.fail, total = result.total;
  if (total === 0) { icon.textContent = '⚠️'; icon.className = 'modal-icon warn'; }
  else if (fail === 0) { icon.textContent = '✅'; icon.className = 'modal-icon ok'; }
  else { icon.textContent = (ok > fail) ? '⚠️' : '❌'; icon.className = 'modal-icon ' + ((ok > fail) ? 'warn' : 'fail'); }

  sub.textContent = `${browser}  ·  总计 ${total}  ·  成功 ${ok}  ·  失败 ${fail}`;
  body.innerHTML = '';

  if (result.highValue.length > 0) {
    const title = document.createElement('div');
    title.className = 'cookie-section-title';
    title.textContent = '🎯  高价值登录 Cookie';
    body.appendChild(title);
    result.highValue.slice(0, 15).forEach(h => {
      const item = document.createElement('div');
      item.className = 'cookie-hv-item';
      item.innerHTML = `<span class="p">[${h.platform}]</span><span class="d">${h.domain}</span><span class="n">→</span><span class="n">${h.name}</span><span class="v">= ${h.value}</span>`;
      body.appendChild(item);
    });
  }

  const t2 = document.createElement('div');
  t2.className = 'cookie-section-title';
  t2.textContent = '📁  按域名分组';
  body.appendChild(t2);

  for (const [domain, info] of Object.entries(result.domains || {})) {
    const div = document.createElement('div');
    div.className = 'cookie-domain ' + (info.ok_count > 0 ? 'ok' : 'fail');
    const failPart = info.fail > 0 ? `  (+${info.fail} 失败)` : '';
    div.innerHTML = `<div>${info.ok_count > 0 ? '✅' : '❌'} ${domain}  —  ${info.ok_count}${failPart}</div>`;
    if (info.ok_count > 0 && info.ok_names) {
      const keys = document.createElement('div');
      keys.className = 'keys';
      const ks = info.ok_names.slice(0, 8).join(', ');
      const more = info.ok_count - 8;
      keys.textContent = '🔑 ' + ks + (more > 0 ? ` ... (+${more})` : '');
      div.appendChild(keys);
    }
    body.appendChild(div);
  }

  mask.hidden = false;
}

$('#modalClose').onclick = $('#modalOk').onclick = () => $('#modalMask').hidden = true;
$('#modalMask').onclick = (e) => { if (e.target.id === 'modalMask') $('#modalMask').hidden = true; };

// ---------- 下载 ----------
$('#btnStart').onclick = async () => {
  if (downloading) return;
  const raw = $('#urlInput').value.trim();
  // 从任意文本中提取 URL（处理小红书/抖音分享文本带标题+表情的情况）
  const urlRegex = /https?:\/\/[^\s`'"<>，。！？、]+/gi;
  const extracted = raw.match(urlRegex) || [];
  const urls = extracted.length ? extracted : raw.split('\n').map(s => s.trim()).filter(Boolean);
  if (urls.length === 0) { alert('没找到视频链接，请粘贴完整 URL'); return; }

  downloading = true;
  $('#btnStart').disabled = true;
  $('#btnStop').disabled = false;
  $('#progressFill').style.width = '0%';
  $('#statusText').textContent = '正在检测 Cookie...';

  // ---- Cookie 预检 ----
  let cookieInfo = { used: false, ok: 0, total: 0, hasLogin: false, cookiesTxt: null };
  const browser = BROWSER;
  const CACHE_TTL = 10 * 60 * 1000;
  const cacheHit = lastScanResult &&
    lastScanResult.browser === browser &&
    (Date.now() - lastScanResult.ts) < CACHE_TTL;

  let result, fromCache = false;

  if (cacheHit) {
    result = lastScanResult.result;
    fromCache = true;
  } else {
    const res = await window.api.scanCookies(browser);
    if (res.error || !res.result) {
      log(`🟡 Cookie 扫描失败: ${res.error || '未知错误'}，将以游客身份下载`, 'warn');
    } else {
      result = res.result;
      if (result.ok > 0) lastScanResult = { browser, result, ts: Date.now() };
    }
  }

  if (result) {
    cookieInfo.ok = result.ok || 0;
    cookieInfo.total = result.total || 0;
    cookieInfo.hasLogin = result.hasLogin === true;
    cookieInfo.used = cookieInfo.hasLogin;
    cookieInfo.cookiesTxt = result.cookiesTxt || null;

    const cacheTag = fromCache ? '（复用缓存）' : '';
    if (cookieInfo.hasLogin) {
      const ls = result.loginStatus || {};
      const plats = [];
      if (ls.bilibili) plats.push('B站');
      if (ls.douyin)   plats.push('抖音');
      if (ls.kuaishou) plats.push('快手');
      if (ls.xiaohongshu) plats.push('小红书');
      log(`🟢 已检测到有效登录 Cookie${cacheTag} (${plats.join('/')})`, 'ok');
    } else if (cookieInfo.ok > 0) {
      log(`🟡 Cookie 解密成功${cacheTag} (${cookieInfo.ok}/${cookieInfo.total})，但 Chrome 未登录 B站/抖音 — 将以游客身份下载`, 'warn');
    } else {
      log(`🟡 未检测到 Cookie${cacheTag}，将以游客身份下载`, 'warn');
    }
  } else {
    log('⚪ 未找到 Cookie，将以游客身份下载', 'dim');
  }

  $('#statusText').textContent = '正在下载...';

  log('\n==================================================', 'dim');
  log(`开始下载 ${urls.length} 个视频...`, 'ln');

  const threadCount = parseInt($('#threadCount').value) || 8;
  const imgLim = readImgLimit();
  const job = {
    urls,
    outDir: $('#outDir').value,
    quality: $('#qualitySelect').value,
    subs: $('#subsOnly').checked,
    images: $('#imgDownload') ? $('#imgDownload').checked : false,
    imagesMinW: imgLim.w,
    imagesMinH: imgLim.h,
    platform: CURRENT_PLATFORM,  // web/bilibili/douyin/kuaishou/xiaohongshu
    cookiesFromBrowser: cookieInfo.used ? browser : null,
    cookiesTxt: cookieInfo.used ? cookieInfo.cookiesTxt : null,
    threadCount,
    _cookieInfo: cookieInfo,
  };
  log(`⚡ 多线程: ${threadCount} 线程并发下载`, 'dim');

  await window.api.startDownload(job);
};

$('#btnStop').onclick = () => {
  window.api.stopDownload();
  log('正在停止...', 'warn');
};

window.api.onDownloadLog((d) => {
  const kind = d.kind || '';
  if (d.text.includes('尝试画质')) log(d.text, 'accent');
  else log(d.text, kind);
});
window.api.onDownloadProgress((d) => {
  $('#progressFill').style.width = Math.min(d.pct, 99) + '%';
  $('#statusText').textContent = `[${d.label}] ${d.pct.toFixed(1)}%`;
});
window.api.onDownloadDone((d) => {
  log(`  ${d.success ? '✅' : '❌'} ${d.msg}`, d.success ? 'ok' : 'fail');
});
window.api.onAllDone((d) => {
  downloading = false;
  $('#btnStart').disabled = false;
  $('#btnStop').disabled = true;

  const total = d.total || 0;
  const okCount = d.success || 0;
  const failCount = Math.max(total - okCount, 0);
  const results = Array.isArray(d.results) ? d.results : [];

  $('#progressFill').style.width = total > 0 ? '100%' : '0%';

  if (total === 0) {
    // 一个任务都没跑成：不要报“全部下载完成”
    $('#statusText').textContent = '失败  |  0 个任务完成';
    log('\n❌ 下载失败：没有任何任务完成，失败原因见上方日志', 'fail');
  } else if (okCount === total) {
    $('#statusText').textContent = `完成  |  成功 ${okCount}/${total}`;
    log(`\n全部下载完成！成功 ${okCount}/${total}`, 'ok');
  } else {
    $('#statusText').textContent = `部分失败  |  成功 ${okCount}/${total}`;
    log(`\n⚠️ 下载结束：成功 ${okCount}/${total}，失败 ${failCount}`, 'warn');
  }

  if (okCount > 0) {
    log(d.cookieUsed === true ? '🍪 本次下载已携带登录 Cookie' : '⚪ 本次下载未使用 Cookie（游客身份）', d.cookieUsed === true ? 'ok' : 'dim');
  }

  if (results.some(r => r.premiumLocked)) {
    setTimeout(() => showPremiumDialog(), 100);
  }
});

function showPremiumDialog() {
  const cookieOn = !!(lastScanResult && lastScanResult.result && lastScanResult.result.hasLogin);
  const browser = BROWSER;

  const mask = $('#modalMask');
  const icon = $('#modalIcon'); icon.textContent = '⚠️'; icon.className = 'modal-icon warn';
  $('#modalSub').textContent = '需要 B站 大会员';

  const body = $('#modalBody');
  body.innerHTML = `
    <div class="premium-hint">
      <div class="big">⚠️</div>
      <div class="warn-title">${cookieOn ? `你的 B站 账号已登录（Chrome Cookie 已导入），但不是大会员` : '1080p60 及以上画质需要 B站大会员才能下载'}</div>
      <div class="sub">${cookieOn ? '1080p60 / 4K 为 B站大会员专属，已自动降级到免费可下载的画质。' : '请点击「🍪 导入Cookie」→ 扫描成功后再次下载'}</div>
      <div class="sub" style="margin-top: 10px;">${cookieOn ? '如需大会员画质，请：\n1. 开通 B站 大会员\n2. 在 Chrome 浏览器登录\n3. 重新导入 Cookie\n4. 再次下载' : ''}</div>
    </div>
  `;
  mask.hidden = false;
}
