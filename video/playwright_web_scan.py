"""通用网页视频扫描器
用法: python playwright_web_scan.py <url> [out_dir] [--cookies cookie_file]

输出 JSON:
{
  "success": true,
  "videos": [
    {"url": "https://xxx.mp4", "title": "...", "kind": "video"|"m3u8", "resolution": 1080},
    ...
  ],
  "pageTitle": "...",
  "pageUrl": "..."
}
"""
import sys, os, json, time, re, hashlib, mimetypes, base64
from urllib.parse import urljoin, urlparse, unquote
import pw_launch

try:
    from playwright.sync_api import sync_playwright
except Exception as _pw_import_error:  # reported as JSON instead of dying silently
    sync_playwright = None
    _PW_IMPORT_ERROR = str(_pw_import_error)

def load_cookies(ctx, path):
    if not path or not os.path.exists(path): return
    cookies = []
    with open(path) as f:
        for line in f:
            if line.startswith('#') or not line.strip(): continue
            parts = line.strip().split('\t')
            if len(parts) < 7: continue
            domain, include_sub, path_p, secure, expires, name, value = parts[:7]
            try: expires_f = float(expires) if expires else -1
            except: expires_f = -1
            ck = {'name': name, 'value': value, 'domain': domain, 'path': path_p,
                  'secure': secure == 'TRUE', 'httpOnly': False, 'sameSite': 'Lax'}
            if expires_f > 0: ck['expires'] = expires_f
            cookies.append(ck)
    if cookies:
        ctx.add_cookies(cookies)
        print(f'[WEB] {len(cookies)} cookies injected', file=sys.stderr)

def guess_resolution(url, headers=None):
    """从 URL 或 Content-Range 猜分辨率"""
    m = re.search(r'(\d{3,4})[pP]', url)
    if m: return int(m.group(1))
    for r in ['2160', '1440', '1080', '720', '480', '360']:
        if r in url: return int(r)
    return 0

def is_video_url(url, ct=''):
    u = url.lower()
    c = ct.lower()
    # 明显不是：静态资源 + m3u8 分片（.ts/.chunk/.segment/.bin 都不能独立算视频）
    if any(x in u for x in ['.css', '.js', '.jpg', '.png', '.gif', '.svg', '.woff', '.ico', '.json', '.xml', '.txt']):
        return False
    if any(x in u for x in ['.ts', '.chunk', '.segment', '.bin', '.part', '.fmp4']):
        return False
    # 明显是：完整视频容器
    if any(x in u for x in ['.mp4', '.m3u8', '.webm', '.mov', '.mkv', '.flv', '.m4v', '.mpd']):
        return True
    if any(x in c for x in ['video/', 'application/vnd.apple.mpegurl', 'application/dash+xml']):
        return True
    # 带 video/stream/media/play 的 CDN URL，但必须有明确的完整视频扩展名
    if any(x in u for x in ['video', 'stream', 'media', 'play', 'vod']):
        if any(ext in u for ext in ['.mp4', '.webm', '.mov', '.m3u8', '.mpd']):
            return True
    return False

# ============ 图片抓取（含广告过滤） ============

# 第三方广告/统计域名：直接判为广告
AD_HOSTS = (
    'doubleclick.net', 'googlesyndication.com', 'googleadservices.com', 'googletagmanager.com',
    'adnxs.com', 'taboola.com', 'outbrain.com', 'criteo.com', 'adsystem.com', '2mdn.net',
    'moatads.com', 'scorecardresearch.com', 'adservice.google.com', 'pagead2.googlesyndication.com',
    'imasdk.googleapis.com', 'adcolony.com', 'media.net', 'yandex.ru/ads', 'adsrvr.org',
)

# 文件名/alt/class 里的“广告、装饰、图标”关键词（按词匹配，避免 adventure 命中 ad）
BAD_TOKENS = {
    'ad', 'ads', 'adv', 'advert', 'adverts', 'advertisement', 'advertising', 'adserver', 'adimg',
    'adbanner', 'adimage', 'adtop', 'adbottom', 'adsbygoogle', 'sponsor', 'sponsored', 'sponsors',
    'promo', 'promotion', 'promotions', 'banner', 'banners', 'logo', 'logos', 'icon', 'icons',
    'favicon', 'sprite', 'sprites', 'avatar', 'avatars', 'thumbdefault', 'placeholder', 'blank',
    'social', 'social-default', 'share', 'qrcode', 'qrcode', 'weixin', 'default',
    'spacer', 'pixel', 'tracking', 'beacon', 'btn', 'button', 'badge', 'qrcode', 'qr', 'sticker',
    'emoji', 'loading', 'lazyload', 'spinner', 'divider', 'separator', 'share', 'sharing',
    'widget', 'sidebar', 'popup', 'modal', 'watermark',
    # 推广/营销位（网页里最常见的“不是广告联盟、但就是广告”）
    'poster', 'cta', 'subscribe', 'newsletter', 'signup', 'sign-up', 'donate',
    'appstore', 'googleplay', 'getapp', 'fullaccess', 'upsell', 'campaign',
    'countdown', 'sweepstake', 'coupon',
}

MIN_W = 340             # 默认：宽度必须大于此值
MIN_H = 185             # 默认：高度必须大于此值
MAX_IMAGES = 80         # 单页最多下载张数
MAX_IMG_BYTES = 12 * 1024 * 1024
MIN_IMG_BYTES = 2048    # 小于 2KB → 占位图/统计像素/极缩略图

# Content-Type → 扩展名（mimetypes 在部分平台不认 webp/avif 等）
CT_EXT = {
    'image/jpeg': '.jpg', 'image/jpg': '.jpg', 'image/pjpeg': '.jpg',
    'image/png': '.png', 'image/apng': '.apng', 'image/gif': '.gif',
    'image/webp': '.webp', 'image/avif': '.avif', 'image/bmp': '.bmp',
    'image/x-ms-bmp': '.bmp', 'image/heic': '.heic', 'image/tiff': '.tiff',
}

IMG_JS = r"""() => {
  const out = [];
  // 真实图片地址：很多站点用 blob: 做懒加载壳，真地址藏在自定义属性里
  // （x-image-loader-url / z-image-loader-url / data-original / data-echo ...）
  const IMG_RE = /^https?:\/\/[^\s"'<>]+\.(?:jpe?g|jfif|png|gif|webp|avif|bmp|tiff?|heic)(?:\?[^\s"'<>]*)?$/i;
  const bestSrcset = (v) => v.split(',').map(s => s.trim().split(/\s+/)[0]).filter(Boolean).pop() || '';
  const collectUrls = (el) => {
    const urls = [];
    if (!el || !el.attributes) return urls;
    for (const a of el.attributes) {
      const v = (a.value || '').trim();
      if (!v) continue;
      if (/srcset$/i.test(a.name)) { const b = bestSrcset(v); if (b && /^https?:/i.test(b)) urls.push(b); }
      else if (IMG_RE.test(v)) urls.push(v);
    }
    return urls;
  };
  const push = (el, src, extra) => {
    if (!src || !/^https?:|^data:|^blob:/.test(src)) return;
    let anc = [];
    let p = el ? el.parentElement : null;
    for (let i = 0; i < 4 && p && p.tagName; i++, p = p.parentElement) {
      anc.push((p.id || '') + ' ' + (p.className && p.className.toString ? p.className.toString() : ''));
    }
    // 广告信号：祖先上的 data-ad_* / tjtagmanager 之类投放标记
    let ad = [];
    let q = el ? el.parentElement : null;
    for (let i = 0; i < 3 && q && q.tagName; i++, q = q.parentElement) {
      for (const a of (q.attributes || [])) {
        const val = String(a.value || '').slice(0, 40);
        if (/^data-ad|^data-event$|^data-page_key$|tjtag/i.test(a.name) || /tjtag/i.test(val) || /^ad[_-]/i.test(val)) {
          ad.push(a.name + '=' + val);
        }
      }
    }
    out.push(Object.assign({
      src: src,
      blobSrc: (el && /^blob:/.test(el.currentSrc || el.src || '')) ? (el.currentSrc || el.src) : '',
      adctx: ad.join(' '),
      alt: (el && el.getAttribute && el.getAttribute('alt')) || '',
      cls: (el && el.className && el.className.toString) ? el.className.toString() : '',
      id: (el && el.id) || '',
      aria: (el && el.getAttribute && (el.getAttribute('aria-label') || el.getAttribute('title'))) || '',
      nw: (el && el.naturalWidth) || 0,
      nh: (el && el.naturalHeight) || 0,
      rw: el && el.getBoundingClientRect ? Math.round(el.getBoundingClientRect().width) : 0,
      rh: el && el.getBoundingClientRect ? Math.round(el.getBoundingClientRect().height) : 0,
      ancestors: anc.join(' | '),
    }, extra || {}));
  };
  document.querySelectorAll('img').forEach(img => {
    const urls = collectUrls(img);
    const cur = img.currentSrc || img.src || '';
    const isShell = !cur || /^(blob|data):/.test(cur);
    if (!isShell) push(img, cur);
    // blob:/data: 壳子（或没有 src）→ 用属性里的真实地址
    urls.forEach(u => { if (u !== cur) push(img, u, { fromAttr: true, shell: isShell }); });
    if (isShell && !urls.length && cur) push(img, cur);
  });
  document.querySelectorAll('picture source[srcset]').forEach(s => {
    const best = s.getAttribute('srcset').split(',').map(x => x.trim().split(/\s+/)[0]).filter(Boolean).pop();
    push(s.parentElement ? s.parentElement.querySelector('img') : null, best, { fromPicture: true });
  });
  const og = document.querySelector('meta[property="og:image"], meta[name="og:image"], meta[name="twitter:image"]');
  if (og && og.content) push(null, og.content, { fromMeta: true });
  return out;
}"""


def _tokens(text):
    return {t for t in re.split(r'[^a-z0-9]+', (text or '').lower()) if t}


def judge_image(cand, page_host):
    """返回 (是否保留, 原因)"""
    src = (cand.get('src') or '').strip()
    if src.startswith('data:'):
        return False, '内嵌 data: 图（占位/装饰）'
    if src.startswith('blob:'):
        # blob 壳子：只有真的解码出大图才收（像素已加载，稍后从页面里读字节）
        nw, nh = cand.get('nw') or 0, cand.get('nh') or 0
        if nw > MIN_W and nh > MIN_H:
            return True, ''
        return False, 'blob 临时图（尺寸不足或未加载）'
    if not src.lower().startswith('http'):
        return False, '非网络图片'

    host = urlparse(src).netloc.lower()
    for bad in AD_HOSTS:
        if bad in host:
            return False, '广告联盟域名'

    path = unquote(urlparse(src).path).lower()
    ext = os.path.splitext(path)[1]
    if ext in ('.svg', '.ico'):
        return False, '图标类格式'

    # 投放位标记：祖先节点上的 data-ad_click / ad_slot_key / tjtagmanager 等
    adctx = cand.get('adctx') or ''
    if adctx and re.search(r'ad_click|ad_slot|ad_type|tjtagmanager', adctx, re.I):
        return False, '广告投放位'

    nw, nh = cand.get('nw') or 0, cand.get('nh') or 0
    rw, rh = cand.get('rw') or 0, cand.get('rh') or 0
    w = nw or rw
    h = nh or rh
    if w and h:
        if w <= MIN_W or h <= MIN_H:
            return False, '尺寸不足（%dx%d，需 >%d×%d）' % (w, h, MIN_W, MIN_H)

    # 关键词：文件名 + alt + class/id + 祖先容器
    hay = ' '.join([os.path.basename(path), cand.get('alt', ''), cand.get('cls', ''),
                    cand.get('id', ''), cand.get('aria', ''), cand.get('ancestors', '')])
    hit = _tokens(hay) & BAD_TOKENS
    if hit:
        return False, '广告/装饰关键词：' + '/'.join(sorted(hit)[:3])

    # 广告平台的“同域推广位”常见路径
    if re.search(r'/(ads?|adv|advert|banners?|sponsors?)/', path):
        return False, '广告路径'

    return True, ''


def _dims_from_bytes(data, ct=''):
    """从文件头读图片宽高（png/jpeg/gif/webp/bmp），读不出返回 (0, 0)"""
    try:
        if data[:8] == b'\x89PNG\r\n\x1a\n':
            w = int.from_bytes(data[16:20], 'big')
            h = int.from_bytes(data[20:24], 'big')
            return w, h
        if data[:6] in (b'GIF87a', b'GIF89a'):
            return int.from_bytes(data[6:8], 'little'), int.from_bytes(data[8:10], 'little')
        if data[:2] == b'BM':
            return (abs(int.from_bytes(data[18:22], 'little', signed=True)),
                    abs(int.from_bytes(data[22:26], 'little', signed=True)))
        if data[:4] == b'RIFF' and data[8:12] == b'WEBP':
            fmt = data[12:16]
            if fmt == b'VP8X':
                w = 1 + int.from_bytes(data[24:27], 'little')
                h = 1 + int.from_bytes(data[27:30], 'little')
                return w, h
            if fmt == b'VP8 ':
                return (int.from_bytes(data[26:28], 'little') & 0x3FFF,
                        int.from_bytes(data[28:30], 'little') & 0x3FFF)
            if fmt == b'VP8L':
                b = int.from_bytes(data[21:25], 'little')
                return (b & 0x3FFF) + 1, ((b >> 14) & 0x3FFF) + 1
        if data[:2] == b'\xff\xd8':
            i, n = 2, len(data)
            while i + 9 < n:
                if data[i] != 0xFF:
                    i += 1
                    continue
                marker = data[i + 1]
                if marker in (0xD8, 0x01) or 0xD0 <= marker <= 0xD7:
                    i += 2
                    continue
                seg = int.from_bytes(data[i + 2:i + 4], 'big')
                if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
                    return (int.from_bytes(data[i + 7:i + 9], 'big'),
                            int.from_bytes(data[i + 5:i + 7], 'big'))
                i += 2 + seg
    except Exception:
        pass
    return 0, 0


def _sniff_mime(data):
    """按文件头判断图片类型（很多图床返回 binary/octet-stream，不可信 CT）"""
    d = data[:16]
    if d[:3] == b'\xff\xd8\xff':
        return 'image/jpeg'
    if d[:8] == b'\x89PNG\r\n\x1a\n':
        return 'image/png'
    if d[:6] in (b'GIF87a', b'GIF89a'):
        return 'image/gif'
    if d[:4] == b'RIFF' and data[8:12] == b'WEBP':
        return 'image/webp'
    if d[:2] == b'BM':
        return 'image/bmp'
    if data[4:8] == b'ftyp':
        brand = data[8:12]
        if brand in (b'avif', b'avis'):
            return 'image/avif'
        if brand[:3] in (b'hei', b'hev', b'mif1'):
            return 'image/heic'
    if d[:4] in (b'II*\x00', b'MM\x00*'):
        return 'image/tiff'
    return ''


def _scroll_all(page, max_s=45):
    """把整页慢慢滚一遍触发懒加载（含 blob 解码型 loader），再等图片解码完，最后回顶部"""
    try:
        page.evaluate("""async (maxMs) => {
          const t0 = Date.now();
          const sleep = (ms) => new Promise(r => setTimeout(r, ms));
          let lastY = -1;
          window.scrollTo(0, 0);
          await sleep(400);
          while (Date.now() - t0 < maxMs) {
            const step = Math.max(300, Math.round(window.innerHeight * 0.8));
            window.scrollBy(0, step);
            await sleep(550);
            const y = window.scrollY;
            const bottom = y + window.innerHeight >= document.documentElement.scrollHeight - 4;
            if (bottom && y === lastY) break;
            lastY = y;
            if (bottom) await sleep(1200);
          }
          // 等所有 img 解码完（懒加载 loader 解 blob 需要时间）
          let stable = 0, prev = -1;
          for (let i = 0; i < 30; i++) {
            const imgs = [...document.querySelectorAll('img')];
            const pending = imgs.filter(im => !im.complete || (im.currentSrc && im.naturalWidth === 0)).length;
            if (pending === 0) { stable++; if (stable >= 2) break; } else stable = 0;
            if (pending === prev) { stable++; if (stable >= 3) break; }
            prev = pending;
            await sleep(400);
          }
          window.scrollTo(0, 0);
          await sleep(500);
        }""", max_s * 1000)
    except Exception as e:
        print('[IMG] 预滚动失败（继续抓图）: %s' % str(e)[:80], flush=True)


_JS_FETCH_B64 = r"""async (u) => {
  const r = await fetch(u);
  if (!r.ok) throw new Error('HTTP ' + r.status);
  const buf = new Uint8Array(await r.arrayBuffer());
  let s = '';
  const CH = 0x8000;
  for (let i = 0; i < buf.length; i += CH) {
    s += String.fromCharCode.apply(null, buf.subarray(i, i + CH));
  }
  return btoa(s);
}"""


def _fetch_in_page(page, url):
    """在页面里取字节（blob:/防盗链图床只能这样拿），返回 bytes"""
    b64 = page.evaluate(_JS_FETCH_B64, url)
    return base64.b64decode(b64) if b64 else b''


def grab_images(page, ctx, final_url, page_title, out_root):
    """收集 + 过滤 + 下载图片，返回统计 dict（失败不抛异常）"""
    stats = {'found': 0, 'kept': 0, 'downloaded': 0, 'filtered': 0,
             'bytes': 0, 'dir': '', 'reasons': {}, 'error': ''}
    _scroll_all(page)
    try:
        cands = page.evaluate(IMG_JS) or []
    except Exception as e:
        stats['error'] = '图片收集失败: %s' % e
        return stats

    page_host = urlparse(final_url).netloc.lower()
    stats['found'] = len(cands)

    # 候选：绝对化 + 结算
    kept = []
    seen = set()
    for c in cands:
        src = urljoin(final_url, (c.get('src') or '').strip())
        c['src'] = src
        ok, why = judge_image(c, page_host)
        if not ok:
            stats['filtered'] += 1
            key = why.split('（')[0]
            stats['reasons'][key] = stats['reasons'].get(key, 0) + 1
            continue
        dedupe_key = src.split('#')[0]
        if dedupe_key in seen:
            stats['filtered'] += 1
            stats['reasons']['重复图片'] = stats['reasons'].get('重复图片', 0) + 1
            continue
        seen.add(dedupe_key)
        kept.append(c)

    stats['kept'] = len(kept)
    if not kept:
        return stats

    # 输出目录：每个链接一个文件夹，文件夹名 = 视频名（这里用页面标题，和 main.js 同一套清洗规则）
    slug = re.sub(r'[\\/:*?"<>|\r\n\t]+', '', page_title or '').strip()
    slug = re.sub(r'\s+', ' ', slug)[:50].rstrip('. ').strip() or 'page'
    img_dir = os.path.join(out_root, slug) if out_root else os.path.join(os.getcwd(), 'downloads', slug)
    os.makedirs(img_dir, exist_ok=True)
    stats['dir'] = img_dir

    hashes = set()
    report = []
    n = 0
    for c in kept:
        if n >= MAX_IMAGES:
            report.append('（已达单页上限 %d 张，其余跳过）' % MAX_IMAGES)
            break
        src = c['src']
        is_blob = src.startswith('blob:')
        if is_blob:
            base_name = re.sub(r'[\\/:*?"<>|]+', '_', (c.get('alt') or '').strip())[:60] or 'image'
            name = base_name
        else:
            name = os.path.basename(unquote(urlparse(src).path)) or 'image'
            name = re.sub(r'[\\/:*?"<>|]+', '_', name)[:80]
        try:
            body, ct = b'', ''
            # blob: 直接问页面要字节；http 先本地请求，被防盗链挡住时再走页面
            if is_blob or not src.lower().startswith('http'):
                body = _fetch_in_page(page, src)
            else:
                try:
                    r = ctx.request.get(src, headers={'Referer': final_url, 'Accept': 'image/*, */*;q=0.8'}, timeout=20000)
                    if r.ok:
                        body = r.body() or b''
                        ct = (r.headers.get('content-type') or '').lower()
                    else:
                        report.append('✗ HTTP %d  %s' % (r.status, src[:90]))
                except Exception as e:
                    report.append('✗ 直连失败(%s)  %s' % (str(e)[:40], src[:70]))
                if (not body or not _sniff_mime(body)) and c.get('blobSrc'):
                    body = _fetch_in_page(page, c['blobSrc'])
            if not body or len(body) > MAX_IMG_BYTES:
                report.append('✗ 体积异常  %s' % src[:80])
                continue
            sniff = _sniff_mime(body)
            # 图床常返回 binary/octet-stream；以文件头为准，CT 只作辅助
            if not sniff and not ct.startswith('image/'):
                report.append('✗ 非图片 %s  %s' % (ct[:30], src[:80]))
                continue
            if sniff:
                ct = sniff
            if len(body) < MIN_IMG_BYTES:
                stats['filtered'] += 1
                stats['reasons']['文件过小（占位/像素）'] = stats['reasons'].get('文件过小（占位/像素）', 0) + 1
                report.append('✗ 文件过小(%dB)  %s' % (len(body), src[:80]))
                continue
            # 尺寸闸门（DOM 尺寸缺失时按文件头补读，确保“只留 >MIN_W × >MIN_H”真的执行）
            w = c.get('nw') or c.get('rw') or 0
            h = c.get('nh') or c.get('rh') or 0
            if not (w and h):
                w, h = _dims_from_bytes(body, ct)
            if not (w and h):
                stats['filtered'] += 1
                key = '尺寸未知'
                stats['reasons'][key] = stats['reasons'].get(key, 0) + 1
                report.append('✗ 尺寸未知  %s' % src[:80])
                continue
            if w <= MIN_W or h <= MIN_H:
                stats['filtered'] += 1
                key = '尺寸不足（需 >%d×%d）' % (MIN_W, MIN_H)
                stats['reasons'][key] = stats['reasons'].get(key, 0) + 1
                report.append('✗ 尺寸不足 %dx%d  %s' % (w, h, src[:80]))
                continue
            digest = hashlib.md5(body).hexdigest()
            if digest in hashes:
                stats['filtered'] += 1
                stats['reasons']['内容重复'] = stats['reasons'].get('内容重复', 0) + 1
                continue
            hashes.add(digest)
            if not os.path.splitext(name)[1]:
                ct_main = ct.split(';')[0].strip()
                name += CT_EXT.get(ct_main) or mimetypes.guess_extension(ct_main) or '.jpg'
            target = os.path.join(img_dir, name)
            base, ext = os.path.splitext(target)
            k = 1
            while os.path.exists(target):
                target = '%s-%d%s' % (base, k, ext)
                k += 1
            with open(target, 'wb') as f:
                f.write(body)
            n += 1
            stats['downloaded'] += 1
            stats['bytes'] += len(body)
            report.append('✓ %s  (%d KB)  %s' % (os.path.basename(target), len(body) // 1024, src[:90]))
        except Exception as e:
            report.append('✗ 下载失败 %s  %s' % (src[:80], str(e)[:60]))

    return stats


def main():
    if len(sys.argv) < 2:
        print('Usage: python playwright_web_scan.py <url> [out_dir] [--cookies path]')
        sys.exit(1)

    url = sys.argv[1]
    out_dir = sys.argv[2] if len(sys.argv) > 2 else 'downloads'
    cookies_path = None
    want_images = False
    global MIN_W, MIN_H
    for i, a in enumerate(sys.argv):
        if a == '--cookies' and i + 1 < len(sys.argv):
            cookies_path = sys.argv[i+1]
        if a == '--images':
            want_images = True
        if a == '--min-w' and i + 1 < len(sys.argv):
            try:
                MIN_W = max(1, min(20000, int(float(sys.argv[i+1]))))
            except Exception:
                pass
        if a == '--min-h' and i + 1 < len(sys.argv):
            try:
                MIN_H = max(1, min(20000, int(float(sys.argv[i+1]))))
            except Exception:
                pass

    if sync_playwright is None:
        print(json.dumps({"success": False, "videos": [], "error": "playwright import failed: " + _PW_IMPORT_ERROR}, ensure_ascii=False))
        sys.exit(0)

    video_urls = []  # [(url, resolution, kind)]
    img_stats = None

    with sync_playwright() as p:
        browser = pw_launch.launch(p)
        ctx = browser.new_context(
            user_agent='Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36',
            viewport={'width': 1280, 'height': 720},
        )
        load_cookies(ctx, cookies_path)

        page = ctx.new_page()

        # 拦截所有响应，收集视频 URL
        def on_resp(resp):
            u = resp.url
            ct = resp.headers.get('content-type', '')
            if is_video_url(u, ct):
                res = guess_resolution(u)
                kind = 'm3u8' if '.m3u8' in u.lower() else 'video'
                video_urls.append((u, res, kind))
        page.on('response', on_resp)

        print(f'[WEB] Loading {url}...', file=sys.stderr)
        load_error = ''
        try:
            resp = page.goto(url, wait_until='domcontentloaded', timeout=45000)
        except Exception as e:
            load_error = str(e).strip()
            print(f'[WEB] Page load error: {load_error}', file=sys.stderr)

        # 滚动 + 等动态内容
        for _ in range(3):
            try: page.evaluate('window.scrollBy(0, 1000)')
            except: pass
            time.sleep(0.8)
        time.sleep(4)

        page_title = page.title()
        final_url = page.url
        print(f'[WEB] Title: {page_title}, final: {final_url}', file=sys.stderr)

        # === DOM 扫描 ===
        dom_videos = page.evaluate('''() => {
            const results = [];
            // 主 frame video
            document.querySelectorAll('video').forEach(v => {
                if (v.src) results.push({url: v.src});
                v.querySelectorAll('source').forEach(s => { if (s.src) results.push({url: s.src}); });
            });
            // iframe 里的 video
            const iframes = document.querySelectorAll('iframe');
            iframes.forEach(iframe => {
                try {
                    const doc = iframe.contentDocument || iframe.contentWindow.document;
                    if (doc) {
                        doc.querySelectorAll('video').forEach(v => {
                            if (v.src) results.push({url: v.src});
                            v.querySelectorAll('source').forEach(s => { if (s.src) results.push({url: s.src}); });
                        });
                    }
                } catch(e) {}
            });
            return results;
        }''')
        for item in (dom_videos or []):
            u = item.get('url', '')
            if u and u.startswith('http'):
                video_urls.append((u, guess_resolution(u), 'm3u8' if '.m3u8' in u else 'video'))

        # === 去重 + 选最佳 ===
        seen = set()
        unique = []
        for u, res, kind in video_urls:
            key = u.split('#')[0].split('?')[0]  # 去掉 hash/query
            if key in seen: continue
            seen.add(key)
            unique.append((u, res, kind))

        # 按分辨率排序（高优先），同分辨率 m3u8 优先
        unique.sort(key=lambda x: (-x[1], 0 if x[2] == 'm3u8' else 1))

        print(f'[WEB] Found {len(unique)} video resources', file=sys.stderr)
        for u, res, kind in unique[:10]:
            print(f'  {kind:5s} {res:4d}p | {u[:100]}', file=sys.stderr)

        # 组装输出
        videos_out = []
        for u, res, kind in unique:
            # 从 URL 猜标题
            name = os.path.basename(u.split('?')[0])
            title = page_title[:40] if page_title else 'video'
            if name and '.' in name and len(name) < 80:
                title = name
            videos_out.append({
                'url': u,
                'title': title,
                'kind': kind,
                'resolution': res,
            })

        # === 图片抓取（勾选“下载图片”时） ===
        img_stats = None
        if want_images:
            if load_error:
                img_stats = {'found': 0, 'kept': 0, 'downloaded': 0, 'filtered': 0,
                             'bytes': 0, 'dir': '', 'reasons': {}, 'error': '页面没打开，跳过图片'}
            else:
                print('[IMG] 收集网页图片（自动过滤广告/图标，仅保留宽 >%d、高 >%d）...' % (MIN_W, MIN_H), file=sys.stderr)
                img_stats = grab_images(page, ctx, final_url, page_title, out_dir)
                if img_stats.get('error'):
                    print('[IMG] ' + img_stats['error'], file=sys.stderr)
                else:
                    if img_stats['downloaded']:
                        print('[IMG] 候选 %d 张，过滤广告等 %d 张，下载 %d 张 → %s'
                              % (img_stats['found'], img_stats['filtered'], img_stats['downloaded'], img_stats['dir']), file=sys.stderr)
                    else:
                        print('[IMG] 候选 %d 张，过滤后没有可下载的图片（%d 张被过滤）'
                              % (img_stats['found'], img_stats['filtered']), file=sys.stderr)

        browser.close()

    out = {
        'success': len(videos_out) > 0,
        'videos': videos_out,
        'pageTitle': page_title,
        'pageUrl': final_url,
    }
    if img_stats is not None:
        out['images'] = img_stats
    if not videos_out:
        if load_error:
            # 页面没正常打开：直接说清是网址/网络问题
            out['error'] = '页面打不开：' + load_error.split('\n')[0][:160]
        else:
            out['error'] = '页面打开了，但没有找到可下载的视频（可能是加密播放或需要登录）'
    print(json.dumps(out, ensure_ascii=False))

if __name__ == '__main__':
    try:
        main()
    except SystemExit:
        raise
    except Exception as _fatal:
        import traceback
        traceback.print_exc(file=sys.stderr)
        # 失败也要输出可解析的 JSON，父进程才能显示真实原因
        print(json.dumps({'success': False, 'videos': [], 'pageTitle': '', 'pageUrl': sys.argv[1] if len(sys.argv) > 1 else '',
                          'error': '%s: %s' % (type(_fatal).__name__, _fatal)}, ensure_ascii=False))
        sys.exit(0)

