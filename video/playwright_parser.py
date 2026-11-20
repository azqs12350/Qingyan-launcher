"""通用 Playwright 视频解析（抖音 + 快手）
用法: python playwright_parser.py <url> <out_dir> [--cookies cookies.txt]
返回 JSON: {success, title, videoUrl, audioUrl, id, platform, error}
"""
import sys, os, json, time, re

def detect_platform(url):
    if 'douyin.com' in url or 'iesdouyin.com' in url:
        return 'douyin'
    if 'kuaishou.com' in url or 'ks.com' in url:
        return 'kuaishou'
    if 'xiaohongshu.com' in url or 'xhscdn.com' in url:
        return 'xiaohongshu'
    return 'unknown'

def extract_video_id(url, platform):
    if platform == 'douyin':
        for pat in [r'/video/(\d+)', r'share/video/(\d+)', r'/note/(\d+)', r'modal_id=(\d+)']:
            m = re.search(pat, url)
            if m: return m.group(1)
    elif platform == 'kuaishou':
        for pat in [r'/short-video/([A-Za-z0-9]+)', r'/photo/([A-Za-z0-9]+)', r'/w/([A-Za-z0-9]+)']:
            m = re.search(pat, url)
            if m: return m.group(1)
    elif platform == 'xiaohongshu':
        for pat in [r'/explore/([A-Za-z0-9]+)', r'/discovery/item/([A-Za-z0-9]+)', r'/note/([A-Za-z0-9]+)']:
            m = re.search(pat, url)
            if m: return m.group(1)
    return 'video'

def main():
    url = sys.argv[1] if len(sys.argv) > 1 else ''
    out_dir = sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser('~')
    cookies_txt = None
    for i, a in enumerate(sys.argv):
        if a == '--cookies' and i + 1 < len(sys.argv):
            cookies_txt = sys.argv[i + 1]

    if not url:
        print(json.dumps({"success": False, "error": "no url"}))
        return

    platform = detect_platform(url)
    video_id = extract_video_id(url, platform)

    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print(json.dumps({"success": False, "error": "playwright not installed"}))
        return

    # 找 Chrome（优先 chromex.exe 便携版）
    chrome_exe = None
    for p in [
        os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Bin\chromex.exe'),
        os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Bin\chrome.exe'),
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    ]:
        if os.path.exists(p):
            chrome_exe = p
            break

    result = {"success": False, "url": url, "platform": platform}

    with sync_playwright() as p:
        try:
            launch_args = {
                'headless': True,
                'args': ['--no-sandbox', '--disable-blink-features=AutomationControlled'],
            }
            if chrome_exe:
                launch_args['executable_path'] = chrome_exe
                launch_args['channel'] = 'chrome'
                print(f'[PW] Chrome: {chrome_exe}', file=sys.stderr)

            browser = p.chromium.launch(**launch_args)
            context = browser.new_context(
                user_agent='Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36',
                viewport={'width': 1280, 'height': 720},
            )

            # 注入 cookies
            if cookies_txt and os.path.exists(cookies_txt):
                cookies = []
                with open(cookies_txt) as f:
                    for line in f:
                        if line.startswith('#') or not line.strip(): continue
                        parts = line.strip().split('\t')
                        if len(parts) < 7: continue
                        domain, include_sub, path, secure, expires, name, value = parts[:7]
                        try: expires_f = float(expires) if expires else -1
                        except: expires_f = -1
                        ck = {'name': name, 'value': value, 'domain': domain,
                              'path': path, 'secure': secure == 'TRUE',
                              'httpOnly': False, 'sameSite': 'Lax'}
                        if expires_f > 0: ck['expires'] = expires_f
                        cookies.append(ck)
                if cookies:
                    context.add_cookies(cookies)
                    print(f'[PW] {len(cookies)} cookies injected', file=sys.stderr)

            page = context.new_page()

            video_track_url = [None]
            audio_track_url = [None]

            # 收集小红书 API JSON 响应（视频 URL 嵌在里面）
            xhs_api_responses = []

            def on_resp(resp):
                u = resp.url
                ct = resp.headers.get('content-type', '').lower()
                # 抖音: douyinvod.com / bytevod.com
                if platform == 'douyin' and ('douyinvod.com' in u or 'bytevod.com' in u):
                    if 'media-video' in u or 'video/avc1' in u:
                        video_track_url[0] = u
                    elif 'media-audio' in u or 'audio-und' in u:
                        audio_track_url[0] = u
                # 快手: gifshow.com / kuaishoucdn.com
                if platform == 'kuaishou' and ('gifshow.com' in u or 'kuaishoucdn.com' in u or 'ks-cdn' in u.lower()):
                    if '.mp4' in u or 'video' in u.lower():
                        if not video_track_url[0]: video_track_url[0] = u
                        elif not audio_track_url[0] and u != video_track_url[0]: audio_track_url[0] = u
                # 小红书: 拦截 API JSON 响应（视频 URL 在 note_info / feed 里）
                if platform == 'xiaohongshu' and 'xiaohongshu.com/api/sns/' in u and 'json' in ct:
                    # 优先抓笔记详情/feed 相关的，跳过 config/user/im 等
                    skip_keywords = ['/config', '/user/', '/im/', '/message', '/search', '/trending', '/emoji', '/collect', '/sem_sdk', '/v1/pj']
                    if not any(k in u for k in skip_keywords):
                        try:
                            body = resp.text()
                            xhs_api_responses.append({'url': u, 'body': body})
                        except:
                            pass
                # 小红书 CDN 直链（备用）
                if platform == 'xiaohongshu' and ('xhscdn.com' in u or 'snssdk.com' in u) and '.mp4' in u:
                    if not video_track_url[0]: video_track_url[0] = u

            page.on('response', on_resp)

            print(f'[PW] Loading {url}...', file=sys.stderr)
            page.goto(url, wait_until='domcontentloaded', timeout=45000)
            time.sleep(6)

            title = page.title()
            print(f'[PW] Title: {title}, APIs captured: {len(xhs_api_responses)}', file=sys.stderr)
            for a in xhs_api_responses:
                # 只打 URL 尾部和响应片段
                try:
                    j = json.loads(a['body'])
                    # 找 data 里最有价值的字段名
                    keys = list(j.get('data', {}).keys()) if isinstance(j.get('data'), dict) else []
                    print(f'  API: ...{a["url"][-80:]} data_keys={keys[:8]}', file=sys.stderr)
                except:
                    print(f'  API: ...{a["url"][-80:]} (non-JSON or error)', file=sys.stderr)

            # === 小红书: 从 API JSON 里挖视频 URL ===
            if platform == 'xiaohongshu' and not video_track_url[0] and xhs_api_responses:
                def find_urls_in_json(obj, depth=0):
                    if depth > 10: return []
                    urls = []
                    if isinstance(obj, str):
                        if ('http' in obj) and (('.mp4' in obj) or ('.m3u8' in obj) or ('xhscdn.com' in obj) or ('snssdk.com' in obj)):
                            if any(x in obj for x in ['video', 'stream', 'media', 'play', 'master']):
                                urls.append(obj)
                    elif isinstance(obj, dict):
                        for v in obj.values(): urls.extend(find_urls_in_json(v, depth+1))
                    elif isinstance(obj, list):
                        for v in obj: urls.extend(find_urls_in_json(v, depth+1))
                    return urls

                for api in xhs_api_responses:
                    try:
                        j = json.loads(api['body'])
                        found = find_urls_in_json(j)
                        if found:
                            print(f'[PW] XHS API {api["url"][-60:]}: found {len(found)} URLs', file=sys.stderr)
                            for fu in found:
                                print(f'  → {fu[:120]}', file=sys.stderr)
                            # 选最佳：mp4 优先
                            for fu in found:
                                if '.mp4' in fu and not video_track_url[0]:
                                    video_track_url[0] = fu
                            if not video_track_url[0] and found:
                                video_track_url[0] = found[0]
                    except Exception as e:
                        print(f'[PW] XHS API parse error: {e}', file=sys.stderr)

            # 尝试从 JSON 数据找备用
            if not video_track_url[0]:
                data = page.evaluate('''() => {
                    try {
                        const sigi = document.getElementById("SIGI_STATE");
                        if (sigi) return JSON.parse(sigi.textContent);
                    } catch(e) {}
                    try {
                        const raw = document.getElementById("__UNIVERSAL_DATA_FOR_REHYDRATION__");
                        if (raw) return JSON.parse(raw.textContent);
                    } catch(e) {}
                    try {
                        const w = window.__APOLLO_STATE__ || window.__NEXT_DATA__ || window.__INIT_PROPS__;
                        if (w) return w;
                    } catch(e) {}
                    return null;
                }''')
                # 快手可能挂在 window.__APOLLO_STATE__ 或直接 RENDER_DATA
                if data:
                    def find_urls(obj, depth=0):
                        if depth > 10: return []
                        urls = []
                        if isinstance(obj, str):
                            if ('.mp4' in obj or '.m3u8' in obj) and ('http' in obj):
                                urls.append(obj)
                        elif isinstance(obj, dict):
                            for v in obj.values(): urls.extend(find_urls(v, depth + 1))
                        elif isinstance(obj, list):
                            for v in obj: urls.extend(find_urls(v, depth + 1))
                        return urls
                    all_urls = find_urls(data)
                    # 选最好的（mp4 优先，排除 thumb/cover）
                    for u in all_urls:
                        if any(x in u for x in ['thumb', 'cover', 'poster', 'snapshot']): continue
                        if '.mp4' in u and not video_track_url[0]:
                            video_track_url[0] = u
                        elif '.mp4' in u and not audio_track_url[0] and u != video_track_url[0]:
                            audio_track_url[0] = u

            # 快手可能 m3u8——告诉调用方用 yt-dlp
            is_m3u8 = video_track_url[0] and '.m3u8' in video_track_url[0]

            print(f'[PW] video={bool(video_track_url[0])}, audio={bool(audio_track_url[0])}, m3u8={is_m3u8}', file=sys.stderr)

            if video_track_url[0]:
                result['success'] = True
                result['title'] = title
                result['videoUrl'] = video_track_url[0]
                result['audioUrl'] = audio_track_url[0]
                result['id'] = video_id
                result['isM3U8'] = is_m3u8
            else:
                result['success'] = False
                result['error'] = 'no video URL found'
                page.screenshot(path=os.path.join(out_dir, f'_{platform}_debug.png'))

            browser.close()
        except Exception as e:
            result['error'] = str(e)
            print(f'[PW] Error: {e}', file=sys.stderr)

    print(json.dumps(result, ensure_ascii=False))

if __name__ == '__main__':
    main()
