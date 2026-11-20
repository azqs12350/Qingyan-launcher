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
import sys, os, json, time, re
from playwright.sync_api import sync_playwright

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

def main():
    if len(sys.argv) < 2:
        print('Usage: python playwright_web_scan.py <url> [out_dir] [--cookies path]')
        sys.exit(1)

    url = sys.argv[1]
    out_dir = sys.argv[2] if len(sys.argv) > 2 else 'downloads'
    cookies_path = None
    for i, a in enumerate(sys.argv):
        if a == '--cookies' and i + 1 < len(sys.argv):
            cookies_path = sys.argv[i+1]

    chrome_exe = None
    for cand in [
        os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Bin\chromex.exe'),
        os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Bin\chrome.exe'),
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    ]:
        if os.path.exists(cand):
            chrome_exe = cand
            break
    video_urls = []  # [(url, resolution, kind)]

    launch_args = dict(
        headless=True,
        args=['--no-sandbox', '--disable-blink-features=AutomationControlled',
              '--disable-web-security', '--disable-features=IsolateOrigins,site-per-process'],
    )
    if chrome_exe:
        launch_args['executable_path'] = chrome_exe
        launch_args['channel'] = 'chrome'

    with sync_playwright() as p:
        browser = p.chromium.launch(**launch_args)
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
        try:
            resp = page.goto(url, wait_until='domcontentloaded', timeout=45000)
        except Exception as e:
            print(f'[WEB] Page load error: {e}', file=sys.stderr)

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

        browser.close()

    print(json.dumps({
        'success': len(videos_out) > 0,
        'videos': videos_out,
        'pageTitle': page_title,
        'pageUrl': final_url,
    }, ensure_ascii=False))

if __name__ == '__main__':
    main()
