# -*- coding: utf-8 -*-
"""
清砚 · 视频下载器
基于 yt-dlp + ffmpeg + customtkinter（夜幕主题）
支持 B站、抖音 等多个平台
"""
import os, re, sys, json, sqlite3, win32crypt, base64
import subprocess
import threading
from pathlib import Path
from collections import defaultdict

# ---------- Crypto ----------
from Cryptodome.Cipher import AES

# ---------- customtkinter 外观初始化 ----------
import customtkinter as ctk
APP_DIR = Path(__file__).parent.resolve()
THEME_FILE = APP_DIR / 'qingyan_theme.json'
ctk.set_appearance_mode('dark')
if THEME_FILE.exists():
    ctk.set_default_color_theme(str(THEME_FILE))

import tkinter as tk
from tkinter import filedialog, messagebox


def _patch_yt_dlp_v20():
    """Monkey-patch yt-dlp，让它识别 Chromium v20 加密前缀"""
    try:
        import yt_dlp.cookies as _cookies_mod
        orig = _cookies_mod.WindowsChromeCookieDecryptor.decrypt

        def patched_decrypt(self, encrypted_value):
            if encrypted_value[:3] == b'v20':
                encrypted_value = b'v10' + encrypted_value[3:]
            return orig(self, encrypted_value)

        if not hasattr(_cookies_mod.WindowsChromeCookieDecryptor, '_v20_patched'):
            _cookies_mod.WindowsChromeCookieDecryptor.decrypt = patched_decrypt
            _cookies_mod.WindowsChromeCookieDecryptor._v20_patched = True
    except Exception:
        pass


# ====== 路径配置 ======
BASE_DIR = Path(__file__).parent.resolve()
TOOLS_DIR = BASE_DIR / "tools"


def find_ffmpeg():
    if TOOLS_DIR.exists():
        for exe in TOOLS_DIR.rglob("ffmpeg.exe"):
            return str(exe)
        for exe in TOOLS_DIR.rglob("ffmpeg"):
            return str(exe)
    try:
        result = subprocess.run(
            ["ffmpeg", "-version"], capture_output=True, text=True, timeout=5
        )
        if result.returncode == 0:
            return "ffmpeg"
    except Exception:
        pass
    return None


FFMPEG_PATH = find_ffmpeg()
DEFAULT_OUT_DIR = BASE_DIR / "downloads"
DEFAULT_OUT_DIR.mkdir(exist_ok=True)

BROWSER_COOKIE_CANDIDATES = ["edge", "chrome", "chromium", "firefox"]
BROWSER_PROCESS_MAP = {
    "edge":     ["msedge.exe", "msedgewebview2.exe"],
    "chrome":   ["chrome.exe"],
    "chromium": ["chrome.exe", "chromium.exe"],
    "firefox":  ["firefox.exe"],
}

# Cookie 中高价值的关键域名关键词（用于快速筛选有效 Cookie）
HIGH_VALUE_COOKIE_KEYWORDS = [
    "SESSDATA", "bili_jct", "DedeUserID", "ttwid",
    "sessionid", "sid_guard", "P_SID", "passport_csrf_token", "remember_me",
]

# 夜幕主题色板
COLOR_BG = '#121419'
COLOR_SURFACE = '#1A1C23'
COLOR_SURFACE2 = '#1F2129'
COLOR_BORDER = '#262933'
COLOR_TEXT = '#F0F1F5'
COLOR_TEXT_2 = '#A3A7B3'
COLOR_TEXT_3 = '#70747F'
COLOR_ACCENT = '#A8BAFF'
COLOR_OK = '#7ee0a0'
COLOR_WARN = '#ffc46b'
COLOR_FAIL = '#ff9d9d'

BILI_QUALITY_TIERS = [
    ("1080p60", "bestvideo[height<=1080][fps>=58]+bestaudio/best[height<=1080][fps>=58]"),
    ("1080p",   "bestvideo[height<=1080]+bestaudio/best[height<=1080]"),
    ("720p",    "bestvideo[height<=720]+bestaudio/best[height<=720]"),
    ("480p",    "bestvideo[height<=480]+bestaudio/best[height<=480]"),
    ("360p",    "bestvideo[height<=360]+bestaudio/best[height<=360]"),
]


# ====== 平台识别 & URL 清洗 ======

def detect_platform(url: str) -> str:
    u = url.lower()
    if "douyin.com" in u or "iesdouyin.com" in u or "v.douyin.com" in u:
        return "douyin"
    if "bilibili.com" in u or "b23.tv" in u:
        return "bilibili"
    return "generic"


def clean_url(url: str) -> str:
    url = url.strip()
    platform = detect_platform(url)
    if platform == "douyin":
        m = re.search(r"modal_id=(\d+)", url)
        if m:
            return f"https://www.douyin.com/video/{m.group(1)}"
        url = url.split("?")[0]
        return url
    if "?" in url:
        url = url.split("?")[0]
    return url


def _is_premium_locked(err_msg: str) -> bool:
    if not err_msg:
        return False
    keywords = [
        "会员", "大会员", "premium", "need cookies", "login",
        "1080P 60帧", "4K", "解锁", "Fresh cookies",
    ]
    return any(k.lower() in err_msg.lower() for k in keywords)


def _build_simple_format(quality, audio_only, platform):
    if audio_only:
        return "bestaudio[ext=m4a]/bestaudio"
    if platform == "douyin":
        return "best"
    q_map = {
        "best": "bestvideo+bestaudio/best",
        "1080p": "bestvideo[height<=1080]+bestaudio/best[height<=1080]",
        "720p": "bestvideo[height<=720]+bestaudio/best[height<=720]",
        "480p": "bestvideo[height<=480]+bestaudio/best[height<=480]",
        "360p": "bestvideo[height<=360]+bestaudio/best[height<=360]",
        "worst": "worstvideo+worstaudio/worst",
    }
    return q_map.get(quality, q_map["best"])


# ====== Cookie 工具 ======

def _kill_browser_processes(browser):
    """taskkill 关闭指定浏览器进程，返回关闭数量"""
    proc_names = BROWSER_PROCESS_MAP.get(browser, [])
    killed = 0
    for name in proc_names:
        try:
            result = subprocess.run(
                ['taskkill', '/F', '/IM', name],
                capture_output=True, text=True, timeout=10,
            )
            if result.returncode == 0:
                killed += 1
        except Exception:
            continue
    return killed


def _scan_browser_cookies(browser):
    """
    直接从浏览器 SQLite 读 cookies 并手动解密（AES-GCM / DPAPI）。
    返回 (None, error_msg) 或 result dict。
    result = {
        'total': int, 'ok': int, 'fail': int,
        'domains': {domain: {'total','ok','fail','keys_ok','sample_values','has_more': bool}},
        'high_value': [...],
    }
    """
    # --- 定位浏览器 User Data 目录 ---
    path_map = {
        'edge':     os.path.expandvars(r'%LOCALAPPDATA%\Microsoft\Edge\User Data'),
        'chrome':   os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\User Data'),
        'chromium': os.path.expandvars(r'%LOCALAPPDATA%\Chromium\User Data'),
    }
    root = path_map.get(browser)
    if not root or not os.path.isdir(root):
        return (None, f'未找到 {browser} 浏览器数据目录')

    # --- 读 Local State 获取 encrypted_key ---
    ls_path = os.path.join(root, 'Local State')
    if not os.path.exists(ls_path):
        return (None, 'Local State 文件不存在')
    try:
        with open(ls_path, 'r', encoding='utf-8') as f:
            local_state = json.load(f)
        oc = local_state.get('os_crypt', {})
        ek_b64 = oc.get('encrypted_key')
        if not ek_b64:
            return (None, 'encrypted_key 缺失')
        raw = base64.b64decode(ek_b64)
        # 去掉 DPAPI / CSDPA 前缀
        if raw[:5] in (b'DPAPI', b'CSDPA'):
            raw = raw[5:]
        aes_key = win32crypt.CryptUnprotectData(raw, None, None, None, 0)[1]
    except Exception as e:
        return (None, f'AES key 解密失败: {e}')

    meta_version = int(oc.get('meta_version', 0))
    hash_prefix = meta_version >= 24

    # --- 遍历 Cookies 数据库 ---
    candidates = []
    for root_dir, dirs, files in os.walk(root):
        for fn in files:
            if fn == 'Cookies':
                candidates.append(os.path.join(root_dir, fn))

    domain_map = defaultdict(lambda: {
        'total': 0, 'ok': 0, 'fail': 0,
        'keys_ok': 0, 'has_more': False, 'sample_values': [],
    })
    db_files_found = len(candidates)
    db_files_read = 0

    db_ok = 0
    for db_path in candidates:
        try:
            conn = sqlite3.connect(db_path)
            cur = conn.cursor()
            # Chromium
            try:
                cur.execute('SELECT host_key, name, encrypted_value FROM cookies')
            except sqlite3.OperationalError:
                cur.execute('SELECT host, name, encrypted_value FROM moz_cookies')
            rows = cur.fetchall()
            db_ok += 1
            db_files_read += 1
            conn.close()
        except Exception:
            continue

        for host, name, ev in rows:
            d = domain_map[host]
            d['total'] += 1

            if not ev or ev == b'':
                d['fail'] += 1
                continue

            # 尝试解密
            plain = None
            try:
                if ev[:3] == b'v10' or ev[:3] == b'v20':
                    ct = ev[3:]
                    nonce = ct[:12]
                    ct_data = ct[12:-16]
                    tag = ct[-16:]
                    cipher = AES.new(aes_key, AES.MODE_GCM, nonce=nonce)
                    dec = cipher.decrypt_and_verify(ct_data, tag)
                    plain = dec.decode('utf-8', errors='replace')
                elif ev[:5] == b'DPAPI':
                    pt = win32crypt.CryptUnprotectData(ev, None, None, None, 0)[1]
                    plain = pt.decode('utf-8', errors='replace') if pt else None
            except Exception:
                plain = None

            if plain is not None:
                d['ok'] += 1
                # 检查是否为高价值 key
                if any(kw.lower() in name.lower() for kw in HIGH_VALUE_COOKIE_KEYWORDS):
                    d['keys_ok'] += 1
                if len(d['sample_values']) < 3:
                    d['sample_values'].append(f'{name}={plain[:40]}')
                else:
                    d['has_more'] = True
            else:
                d['fail'] += 1

    total = sum(v['total'] for v in domain_map.values())
    ok = sum(v['ok'] for v in domain_map.values())
    fail = total - ok

    # 按域名归类（bilibili/douyin/bytedance/youtube/google/其他）
    domains = {'bilibili': {}, 'douyin': {}, 'bytedance': {},
               'youtube': {}, 'google': {}, 'unknown': {}}
    for host, v in domain_map.items():
        h = host.lower()
        if 'bilibili' in h or 'b23.tv' in h:
            domains['bilibili'][host] = v
        elif 'douyin' in h or 'iesdouyin' in h:
            domains['douyin'][host] = v
        elif 'bytedance' in h or 'bytecdn' in h or 'snssdk' in h:
            domains['bytedance'][host] = v
        elif 'youtube' in h or 'googlevideo' in h:
            domains['youtube'][host] = v
        elif 'google' in h:
            domains['google'][host] = v
        else:
            domains['unknown'][host] = v

    # 高价值 Cookie
    high_value = []
    for host, v in domain_map.items():
        if v['keys_ok'] > 0:
            for sv in v['sample_values']:
                high_value.append((host, sv))

    # 按 total 降序排序 unknown 域名
    domains['unknown'] = dict(sorted(
        domains['unknown'].items(), key=lambda x: x[1]['total'], reverse=True
    )[:40])

    return {
        'total': total,
        'ok': ok,
        'fail': fail,
        'db_files_found': db_files_found,
        'db_files_read': db_files_read,
        'domains': domains,
        'high_value': high_value,
    }


# ====== yt-dlp 封装 ======

# 已知的 cookiesfrombrowser 失败模式
COOKIE_DB_LOCK_PATTERNS = [
    "could not copy chrome cookie database",
    "could not copy chrome cookie",
    "cookiesfrombrowser",
    "locked",
    "being used by another process",
]

# 抖音必须带 Cookie 的错误关键字
DOUYIN_NEED_COOKIE_PATTERNS = [
    "fresh cookies",
    "need cookies",
    "cookie",
    "login",
    "sign",
    "signature",
    "verify",
    "forbidden",
    "403",
]


def _classify_error(err_str, platform, had_cookie_arg):
    """
    根据 yt-dlp 异常字符串 + 场景，把错误归类为：
      'cookie_db_locked'  — 浏览器 Cookie DB 被锁（需关浏览器）
      'cookie_invalid'    — Cookie 存在但已过期/无效
      'need_cookie'       — 该平台需要 Cookie 但没有提供
      'premium_locked'    — B站大会员限制
      'generic'           — 其他未知错误
    """
    if not err_str:
        return 'generic', ''
    lower = err_str.lower()

    # 1) Cookie DB 被锁
    if any(p in lower for p in COOKIE_DB_LOCK_PATTERNS):
        action = "请先关闭所有浏览器窗口后重试（Cookie 数据库被浏览器占用）"
        return 'cookie_db_locked', action

    # 2) 平台需要 Cookie（但我们传了 cookiesfrombrowser 却仍然报 cookie 相关）
    if platform == 'douyin':
        if any(p in lower for p in DOUYIN_NEED_COOKIE_PATTERNS):
            if had_cookie_arg:
                action = "Cookie 已过期或无效，请重新打开浏览器登录抖音后再导入"
                return 'cookie_invalid', action
            else:
                action = "抖音强制需要 Cookie，请勾选「自动从浏览器导入 Cookie」并关闭浏览器后重试"
                return 'need_cookie', action

    # 3) B站大会员
    if _is_premium_locked(err_str):
        return 'premium_locked', ''

    return 'generic', ''


def run_ytdlp(url, out_dir, quality="best", download_audio_only=False,
              download_subs=False, cookies_from_browser=None,
              progress_cb=None, done_cb=None, yt_logger=None):
    """
    调用 yt-dlp 下载视频。
    B站 quality='best' 时自动从最高画质降级尝试，直到成功。
    抖音如果没传 Cookie，直接拒绝并提示。

    done_cb(success: bool, msg: str, details: dict | None)
    """
    import yt_dlp
    _patch_yt_dlp_v20()

    url = clean_url(url)
    platform = detect_platform(url)
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    outtmpl = str(out_dir / "%(title)s [%(id)s].%(ext)s")

    # ---------- 抖音前置：没有 Cookie 就直接拒绝 ----------
    if platform == 'douyin' and not cookies_from_browser:
        msg = "抖音下载必须使用浏览器 Cookie。\n请勾选「自动从浏览器导入 Cookie」，并关闭浏览器窗口后重试。"
        if done_cb:
            done_cb(False, msg, {
                'premium_required': True,
                'logged_in': False,
                'cookies_source': None,
                'attempted_qualities': [],
                'final_quality': None,
                'error_category': 'need_cookie',
            })
        return

    # ---------- opts 构建 ----------
    def _make_opts(fmt_selector):
        opts = {
            "outtmpl": outtmpl,
            "format": fmt_selector,
            "merge_output_format": "mp4",
            "overwrites": True,
            "noplaylist": False,
            "retries": 5,
            "fragment_retries": 5,
            "http_headers": {
                "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                              "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
                "Referer": "https://www.bilibili.com/" if platform == "bilibili"
                           else "https://www.douyin.com/",
            },
            "quiet": False,
            "no_warnings": False,
            "ignoreerrors": False,
        }
        if FFMPEG_PATH:
            opts["ffmpeg_location"] = str(Path(FFMPEG_PATH).parent)
        if download_subs:
            opts["writesubtitles"] = True
            opts["writeautomaticsub"] = True
            opts["subtitleslangs"] = ["zh-CN", "zh-Hans", "en"]
            opts["subtitlesformat"] = "srt"
        if cookies_from_browser:
            opts["cookiesfrombrowser"] = (cookies_from_browser,)
        if progress_cb:
            opts["progress_hooks"] = [progress_cb]
        if yt_logger:
            opts["logger"] = yt_logger
        return opts

    details = {
        'premium_required': False,
        'logged_in': bool(cookies_from_browser),
        'cookies_source': cookies_from_browser,
        'attempted_qualities': [],
        'final_quality': None,
    }

    # ---------- 抖音 / generic / 指定了非 best 的 B站 ----------
    if platform != "bilibili" or quality != "best":
        fmt_selector = _build_simple_format(quality, download_audio_only, platform)
        try:
            with yt_dlp.YoutubeDL(_make_opts(fmt_selector)) as ydl:
                ydl.download([url])
            details['final_quality'] = quality
            if done_cb:
                done_cb(True, f"下载完成 (画质: {quality})", details)
        except Exception as e:
            err_str = str(e)
            details['logged_in'] = bool(cookies_from_browser)
            # 分类错误
            category, action = _classify_error(err_str, platform, bool(cookies_from_browser))
            details['error_category'] = category
            if category == 'premium_locked':
                details['premium_required'] = True
            if action:
                err_str = f"{err_str}\n\n💡 {action}"
            if done_cb:
                done_cb(False, err_str, details)
        return

    # ---------- B站 best：自动降级链路 ----------
    for idx, (q_label, fmt_selector) in enumerate(BILI_QUALITY_TIERS):
        details['attempted_qualities'].append(q_label)
        try:
            if yt_logger:
                yt_logger._log(f"  尝试画质: {q_label}", color="#A8BAFF")
            with yt_dlp.YoutubeDL(_make_opts(fmt_selector)) as ydl:
                ydl.download([url])
            details['final_quality'] = q_label
            if idx > 0:
                details['logged_in'] = bool(cookies_from_browser)
            if done_cb:
                msg = f"下载完成 (画质: {q_label})"
                done_cb(True, msg, details)
            return
        except Exception as e:
            err_str = str(e)
            if yt_logger:
                yt_logger._log(f"  {q_label} 失败: {err_str}", color="#ffc46b")
            if _is_premium_locked(err_str):
                details['premium_required'] = True
                details['logged_in'] = bool(cookies_from_browser)
                if idx == 0 and yt_logger:
                    yt_logger._log(
                        "  ⓘ 检测到大会员/登录限制，尝试降级画质下载...",
                        color="#ffc46b")

    # 全部画质都失败
    if done_cb:
        hint = ""
        if details['premium_required']:
            if cookies_from_browser:
                hint = "（账号不是大会员）"
            else:
                hint = "（未登录，需要导入 Cookie）"
        done_cb(False, f"全部画质尝试失败{hint}", details)


# ==========================================================================
# UI 层
# ==========================================================================

class VideoDownloaderApp(ctk.CTk):

    # ------ 窗口尺寸 ------
    WINDOW_W = 960
    WINDOW_H = 760
    MIN_W = 860
    MIN_H = 680

    def __init__(self):
        super().__init__()

        self.title("清砚 · 视频下载器")
        icon_path = APP_DIR / "assets" / "icons" / "app_icon.ico"
        if icon_path.exists():
            self.after(100, lambda: self.iconbitmap(str(icon_path)))
        self.geometry(f"{self.WINDOW_W}x{self.WINDOW_H}")
        self.minsize(self.MIN_W, self.MIN_H)
        self._center_window()

        self.is_downloading = False
        self.stop_flag = False
        self._download_summary = {}

        # ------ 字体 ------
        font_title = ctk.CTkFont(family="Microsoft YaHei UI", size=16, weight="bold")
        font_section = ctk.CTkFont(family="Microsoft YaHei UI", size=13, weight="bold")
        font_normal = ctk.CTkFont(family="Microsoft YaHei UI", size=12)
        font_small = ctk.CTkFont(family="Microsoft YaHei UI", size=10)
        font_mono = ctk.CTkFont(family="Consolas", size=12)

        # ------ 自定义标题栏（无边框，自绘） ------
        self.overrideredirect(True)
        self.configure(bg=COLOR_BG)

        # 外层容器
        outer = ctk.CTkFrame(self, fg_color=COLOR_SURFACE2, corner_radius=12)
        outer.pack(fill=tk.BOTH, expand=True, padx=4, pady=4)

        # ------ 标题栏 ------
        titlebar = ctk.CTkFrame(outer, fg_color=COLOR_SURFACE2, height=44, corner_radius=0)
        titlebar.pack(fill=tk.X, side=tk.TOP)
        titlebar.pack_propagate(False)

        ctk.CTkLabel(
            titlebar, text="🎬  清砚 · 视频下载器",
            font=font_title, text_color=COLOR_TEXT,
        ).pack(side=tk.LEFT, padx=16)

        # 右侧状态标签（ffmpeg / yt-dlp）
        ffmpeg_state = "✅ ffmpeg" if FFMPEG_PATH else "❌ ffmpeg 未找到"
        ytdlp_state = "✅ yt-dlp"
        try:
            import yt_dlp
        except Exception:
            ytdlp_state = "❌ yt-dlp 未安装"

        ctk.CTkLabel(
            titlebar, text=ytdlp_state, font=font_small,
            text_color=COLOR_TEXT_3 if '❌' in ytdlp_state else COLOR_OK,
        ).pack(side=tk.RIGHT, padx=8)
        ctk.CTkLabel(
            titlebar, text=ffmpeg_state, font=font_small,
            text_color=COLOR_TEXT_3 if '❌' in ffmpeg_state else COLOR_OK,
        ).pack(side=tk.RIGHT, padx=4)

        # 拖动
        for child in titlebar.winfo_children():
            child.bind("<Button-1>", self._start_move)
            child.bind("<B1-Motion>", self._on_move)
        titlebar.bind("<Button-1>", self._start_move)
        titlebar.bind("<B1-Motion>", self._on_move)
        titlebar.bind("<Button-1>", lambda e: None)  # 让文字不拦截

        # ------ 主体 ------
        body = ctk.CTkFrame(outer, fg_color="transparent")
        body.pack(fill=tk.BOTH, expand=True, padx=12, pady=(0, 12))

        # 顶部：标签页 + URL 卡片 + 设置卡片
        top = ctk.CTkFrame(body, fg_color="transparent")
        top.pack(fill=tk.X)

        # 平台标签页
        self.tab_var = ctk.StringVar(value="douyin")
        tab_frame = ctk.CTkFrame(top, fg_color="transparent")
        tab_frame.pack(fill=tk.X)

        self.tab_seg = ctk.CTkSegmentedButton(
            tab_frame,
            values=["bilibili", "douyin"],
            variable=self.tab_var,
            fg_color=COLOR_SURFACE,
            selected_color=COLOR_ACCENT,
            selected_hover_color=COLOR_ACCENT,
            command=self._on_tab_change,
            height=34,
        )
        self.tab_seg.pack(fill=tk.X)

        # URL 卡片
        url_card = ctk.CTkFrame(body, fg_color=COLOR_SURFACE, corner_radius=10)
        url_card.pack(fill=tk.X, pady=(12, 0))

        ctk.CTkLabel(
            url_card, text="📥  视频链接（每行一个，支持批量）",
            font=font_section, text_color=COLOR_TEXT_2,
        ).pack(anchor=tk.W, padx=14, pady=(12, 6))

        self.url_text = ctk.CTkTextbox(
            url_card, height=80, font=font_mono,
            fg_color=COLOR_BG, text_color=COLOR_TEXT,
            corner_radius=6, border_width=1, border_color=COLOR_BORDER,
        )
        self.url_text.pack(fill=tk.X, padx=14, pady=(0, 12))

        # 设置卡片
        settings_card = ctk.CTkFrame(body, fg_color=COLOR_SURFACE, corner_radius=10)
        settings_card.pack(fill=tk.X, pady=(10, 0))

        row1 = ctk.CTkFrame(settings_card, fg_color="transparent")
        row1.pack(fill=tk.X, padx=14, pady=(12, 6))

        ctk.CTkLabel(row1, text="画质:", font=font_normal,
                     text_color=COLOR_TEXT_2).pack(side=tk.LEFT)
        self.quality_var = ctk.StringVar(value="最高画质（自动降级）")
        quality_menu = ctk.CTkOptionMenu(
            row1,
            values=["最高画质（自动降级）", "best", "1080p", "720p", "480p", "360p", "worst"],
            variable=self.quality_var,
            fg_color=COLOR_BG, button_color=COLOR_BG,
            font=font_normal, height=32, width=180,
        )
        quality_menu.pack(side=tk.LEFT, padx=(8, 20))

        ctk.CTkLabel(row1, text="保存到:", font=font_normal,
                     text_color=COLOR_TEXT_2).pack(side=tk.LEFT)
        self.outdir_var = ctk.StringVar(value=str(DEFAULT_OUT_DIR))
        outdir_entry = ctk.CTkEntry(
            row1, textvariable=self.outdir_var, font=font_normal,
            fg_color=COLOR_BG, height=32, width=340,
        )
        outdir_entry.pack(side=tk.LEFT, padx=(8, 4))

        ctk.CTkButton(
            row1, text="浏览...", width=70, height=32,
            fg_color=COLOR_SURFACE2, hover_color=COLOR_BORDER,
            text_color=COLOR_TEXT, font=font_normal,
            command=self._choose_outdir,
        ).pack(side=tk.LEFT, padx=(0, 4))

        ctk.CTkButton(
            row1, text="📂", width=36, height=32,
            fg_color=COLOR_SURFACE2, hover_color=COLOR_BORDER,
            text_color=COLOR_TEXT, font=font_normal,
            command=self._open_outdir,
        ).pack(side=tk.LEFT)

        row2 = ctk.CTkFrame(settings_card, fg_color="transparent")
        row2.pack(fill=tk.X, padx=14, pady=(0, 6))

        self.audio_only_var = ctk.BooleanVar(value=False)
        ctk.CTkCheckBox(
            row2, text="仅下载音频", variable=self.audio_only_var,
            font=font_normal, text_color=COLOR_TEXT_2, fg_color=COLOR_ACCENT,
            border_color=COLOR_BORDER, hover_color=COLOR_BORDER,
            height=32,
        ).pack(side=tk.LEFT)

        self.subs_var = ctk.BooleanVar(value=False)
        ctk.CTkCheckBox(
            row2, text="下载字幕（中文）", variable=self.subs_var,
            font=font_normal, text_color=COLOR_TEXT_2, fg_color=COLOR_ACCENT,
            border_color=COLOR_BORDER, hover_color=COLOR_BORDER,
            height=32,
        ).pack(side=tk.LEFT, padx=(16, 0))

        row3 = ctk.CTkFrame(settings_card, fg_color="transparent")
        row3.pack(fill=tk.X, padx=14, pady=(0, 12))

        self.auto_cookie_var = ctk.BooleanVar(value=True)
        ctk.CTkCheckBox(
            row3, text="自动从本机浏览器导入 Cookie（B站大会员 / 抖音必需）",
            variable=self.auto_cookie_var,
            font=font_normal, text_color=COLOR_TEXT_2, fg_color=COLOR_ACCENT,
            border_color=COLOR_BORDER, hover_color=COLOR_BORDER,
            height=32,
        ).pack(side=tk.LEFT)

        ctk.CTkLabel(
            row3, text="浏览器:", font=font_normal,
            text_color=COLOR_TEXT_2,
        ).pack(side=tk.LEFT, padx=(16, 6))

        self.browser_var = ctk.StringVar(value="edge")
        ctk.CTkComboBox(
            row3, values=BROWSER_COOKIE_CANDIDATES, variable=self.browser_var,
            height=32, width=120, state="readonly",
            fg_color=COLOR_BG, button_color=COLOR_BG,
            font=font_normal,
        ).pack(side=tk.LEFT)

        ctk.CTkButton(
            row3, text="🔍 测试导入", width=100, height=32,
            fg_color=COLOR_SURFACE2, hover_color=COLOR_BORDER,
            text_color=COLOR_TEXT, font=font_normal,
            command=self._test_cookie_import,
        ).pack(side=tk.LEFT, padx=(10, 8))

        self.cookie_status_var = ctk.StringVar(value="")
        self.cookie_status_label = ctk.CTkLabel(
            row3, textvariable=self.cookie_status_var,
            font=font_small, text_color=COLOR_TEXT_3,
        )
        self.cookie_status_label.pack(side=tk.LEFT)

        ctk.CTkLabel(
            settings_card,
            text="  💡 使用前请先关闭所有浏览器窗口，否则 Cookie 数据库会被锁定",
            font=font_small, text_color=COLOR_TEXT_3,
        ).pack(anchor=tk.W, padx=14, pady=(0, 4))

        # ------ 操作卡片 ------
        action_card = ctk.CTkFrame(body, fg_color="transparent")
        action_card.pack(fill=tk.X, pady=(10, 0))

        # 进度条
        self.progress = ctk.CTkProgressBar(
            action_card, height=14,
            fg_color=COLOR_SURFACE2, progress_color=COLOR_ACCENT,
            corner_radius=7, border_width=0,
        )
        self.progress.set(0)
        self.progress.pack(fill=tk.X)

        # 按钮行
        btn_row = ctk.CTkFrame(action_card, fg_color="transparent")
        btn_row.pack(fill=tk.X, pady=(10, 0))

        self.status_var = ctk.StringVar(
            value="就绪  |  拖入链接或粘贴后点「开始下载」")
        ctk.CTkLabel(
            btn_row, textvariable=self.status_var,
            font=font_normal, text_color=COLOR_TEXT_2,
        ).pack(side=tk.LEFT)

        self.stop_btn = ctk.CTkButton(
            btn_row, text="■ 停止", width=100, height=36,
            fg_color="#4a3037", hover_color="#5a3c44",
            text_color=COLOR_FAIL, font=font_normal,
            state="disabled", command=self._stop_download,
        )
        self.stop_btn.pack(side=tk.RIGHT, padx=(8, 0))

        self.start_btn = ctk.CTkButton(
            btn_row, text="▶ 开始下载", width=130, height=36,
            fg_color=COLOR_ACCENT, hover_color=COLOR_ACCENT,
            text_color="#121419", font=font_section,
            state="normal", command=self._start_download,
        )
        self.start_btn.pack(side=tk.RIGHT)

        # ------ 底部：打开目录 + 日志 ------
        bottom = ctk.CTkFrame(body, fg_color="transparent")
        bottom.pack(fill=tk.BOTH, expand=True, pady=(10, 0))

        ctk.CTkButton(
            bottom, text="📂 打开下载目录", width=140, height=32,
            fg_color=COLOR_SURFACE2, hover_color=COLOR_BORDER,
            text_color=COLOR_TEXT, font=font_normal,
            command=self._open_outdir,
        ).pack(anchor=tk.W, pady=(0, 6))

        log_card = ctk.CTkFrame(bottom, fg_color=COLOR_SURFACE, corner_radius=10)
        log_card.pack(fill=tk.BOTH, expand=True)

        ctk.CTkLabel(
            log_card, text="📋  运行日志",
            font=font_section, text_color=COLOR_TEXT_2,
        ).pack(anchor=tk.W, padx=14, pady=(10, 6))

        self.log_text = ctk.CTkTextbox(
            log_card, font=ctk.CTkFont(family="Consolas", size=11),
            fg_color=COLOR_BG, text_color=COLOR_TEXT,
            corner_radius=6, border_width=0,
            wrap="word",
        )
        self.log_text.pack(fill=tk.BOTH, expand=True, padx=14, pady=(0, 12))

        # 日志 tag 颜色
        self.log_text.tag_config("ok", foreground=COLOR_OK)
        self.log_text.tag_config("warn", foreground=COLOR_WARN)
        self.log_text.tag_config("fail", foreground=COLOR_FAIL)
        self.log_text.tag_config("accent", foreground=COLOR_ACCENT)
        self.log_text.tag_config("dim", foreground=COLOR_TEXT_3)

        # ------ 环境自检 ------
        self._check_yt_dlp()
        self._log("==================================================", "dim")
        self._log(f"yt-dlp: {'OK' if 'yt_dlp' in sys.modules else 'MISSING'}",
                  "ok" if 'yt_dlp' in sys.modules else "fail")
        self._log(f"ffmpeg: {'OK' if FFMPEG_PATH else 'MISSING'}  {FFMPEG_PATH or ''}",
                  "ok" if FFMPEG_PATH else "fail")
        self._log(f"默认下载目录: {DEFAULT_OUT_DIR}", "dim")
        self._log("==================================================", "dim")

    # ---------- 窗口辅助 ----------

    def _check_yt_dlp(self):
        try:
            import yt_dlp
        except Exception:
            self.status_var.set("yt-dlp 未安装，请先执行 pip install yt-dlp")

    def _center_window(self):
        self.update_idletasks()
        w, h = self.WINDOW_W, self.WINDOW_H
        sw = self.winfo_screenwidth()
        sh = self.winfo_screenheight()
        x = max((sw - w) // 2, 0)
        y = max((sh - h) // 2, 0)
        self.geometry(f"+{x}+{y}")

    def _start_move(self, e):
        self._drag_x = e.x_root - self.winfo_x()
        self._drag_y = e.y_root - self.winfo_y()

    def _on_move(self, e):
        if hasattr(self, '_drag_x'):
            self.geometry(
                f"+{e.x_root - self._drag_x}+{e.y_root - self._drag_y}")

    def _on_tab_change(self, val):
        self.status_var.set(f"已切换到 {val} 平台")

    def _choose_outdir(self):
        d = filedialog.askdirectory(title="选择保存位置")
        if d:
            self.outdir_var.set(d)

    def _open_outdir(self):
        d = self.outdir_var.get().strip()
        if d:
            if not os.path.exists(d):
                os.makedirs(d, exist_ok=True)
            os.startfile(d)

    # ---------- Cookie 测试 ----------

    def _test_cookie_import(self):
        """测试浏览器 Cookie 能否正常读取"""
        browser = self.browser_var.get()
        # 先提示关浏览器
        if not messagebox.askyesno(
                "关闭浏览器",
                f"为避免 Cookie 数据库被锁定，需要先关闭所有 {browser} 浏览器窗口。\n是否继续？"):
            return

        self.cookie_status_var.set("正在关闭浏览器...")
        self.cookie_status_label.configure(text_color=COLOR_TEXT_3)
        self.update_idletasks()

        killed = _kill_browser_processes(browser)
        import time; time.sleep(0.3)
        if killed:
            self._log(f"已关闭 {killed} 个 {browser} 进程", "accent")

        self.cookie_status_var.set("扫描 Cookie 中...")
        self.update_idletasks()

        result = _scan_browser_cookies(browser)
        if isinstance(result, tuple) and result[0] is None:
            self.cookie_status_var.set("❌ 读取失败")
            self.cookie_status_label.configure(text_color=COLOR_FAIL)
            self._log(f"Cookie 扫描失败: {result[1]}", "fail")
            messagebox.showerror("Cookie 扫描失败", result[1])
            return

        total, ok, fail = result['total'], result['ok'], result['fail']
        self.cookie_status_var.set(
            f"✅ {total} 条 Cookie（ok={ok}, fail={fail}）")
        self.cookie_status_label.configure(
            text_color=COLOR_OK if ok > 0 else COLOR_WARN)
        self._log(f"Cookie 扫描完成: total={total}, ok={ok}, fail={fail}",
                  "ok" if ok > 0 else "warn")
        self._show_cookie_report(browser, result)

    def _show_cookie_report(self, browser, result):
        total, ok, fail = result['total'], result['ok'], result['fail']

        top = ctk.CTkToplevel(self)
        top.title(f"Cookie 导入报告 · {browser}")
        top.update_idletasks()
        sx = self.winfo_x() + self.winfo_width() // 2 - 400
        sy = self.winfo_y() + self.winfo_height() // 2 - 340
        top.geometry(f"800x680+{sx}+{sy}")
        top.transient(self); top.lift()

        frame = ctk.CTkFrame(top, fg_color=COLOR_SURFACE2)
        frame.pack(fill=tk.BOTH, expand=True, padx=8, pady=8)

        # 头部：成功/失败汇总
        header = ctk.CTkFrame(frame, fg_color="transparent")
        header.pack(fill=tk.X, padx=14, pady=12)

        ctk.CTkLabel(
            header, text="  Cookie 导入报告",
            font=ctk.CTkFont(size=15, weight="bold"),
            text_color=COLOR_TEXT,
        ).pack(side=tk.LEFT)

        status_color = COLOR_OK if fail == 0 else COLOR_FAIL if ok == 0 else COLOR_WARN
        icon = "✅" if fail == 0 else "❌" if ok == 0 else "⚠️"
        ctk.CTkLabel(
            header,
            text=f"{icon}  {total} 条 Cookie（ok={ok}, fail={fail}）",
            font=ctk.CTkFont(size=13),
            text_color=status_color,
        ).pack(side=tk.RIGHT)

        # 滚动区：各平台域名详情
        scroll = ctk.CTkScrollableFrame(frame, fg_color=COLOR_SURFACE,
                                        corner_radius=8)
        scroll.pack(fill=tk.BOTH, expand=True, padx=12, pady=(0, 12))

        for key, val in result['domains'].items():
            if not val:
                continue
            total_d = sum(v['total'] for v in val.values())
            ok_d = sum(v['ok'] for v in val.values())
            fail_d = sum(v['fail'] for v in val.values())
            dom_ok = ok_d > 0
            color = COLOR_OK if dom_ok else COLOR_FAIL

            ctk.CTkLabel(
                scroll,
                text=f"【{key}】 total={total_d}  ok={ok_d}  fail={fail_d}",
                font=ctk.CTkFont(size=12, weight="bold"),
                text_color=color,
            ).pack(anchor=tk.W, padx=10, pady=(6, 2))

            for p, d in val.items():
                keys = ", ".join(d['sample_values'])
                if d['has_more']:
                    keys += "..."
                info = f"  {p}: {keys}".replace('\n', ' ')
                ctk.CTkLabel(
                    scroll, text=info,
                    font=ctk.CTkFont(size=11),
                    text_color=COLOR_TEXT_3, wraplength=750,
                ).pack(anchor=tk.W, padx=16)

        ctk.CTkButton(
            frame, text="关闭", width=100, height=32,
            fg_color=COLOR_ACCENT, hover_color=COLOR_ACCENT,
            text_color="#121419", command=top.destroy,
        ).pack(pady=12)

    # ---------- 下载调度 ----------

    def _start_download(self):
        """【bug fix #1】抖音没有 Cookie 时前置拦截，不进入下载流程"""
        if self.is_downloading:
            return

        raw = self.url_text.get("1.0", tk.END).strip()
        urls = [u.strip() for u in raw.splitlines() if u.strip()]
        if not urls:
            messagebox.showwarning("提示", "请先粘贴视频链接")
            return

        quality = self.quality_var.get()
        if quality == "最高画质（自动降级）":
            quality = "best"

        # ★ bug fix #1：抖音必须有 Cookie
        if self.tab_var.get() == "douyin" and not self.auto_cookie_var.get():
            messagebox.showwarning(
                "抖音需要 Cookie",
                "抖音强制需要 Cookie。\n\n请勾选「自动从浏览器导入 Cookie」→ 选 Edge/Chrome\n"
                "并在开始下载前先关闭浏览器窗口。"
            )
            return

        self.is_downloading = True
        self.stop_flag = False
        self.start_btn.configure(state="disabled")
        self.stop_btn.configure(state="normal")
        self.progress.set(0)
        self._log("\n" + "=" * 50, "dim")

        # Cookie 参数
        cookies = self.browser_var.get() if self.auto_cookie_var.get() else None

        t = threading.Thread(
            target=self._download_worker,
            args=(
                urls,
                self.outdir_var.get().strip(),
                quality,
                self.audio_only_var.get(),
                self.subs_var.get(),
                cookies,
            ),
            daemon=True,
        )
        t.start()

    def _stop_download(self):
        self.stop_flag = True
        self.status_var.set("正在停止...")
        self._log("\n正在停止（当前文件可能需要几秒）...", "warn")

    def _download_worker(self, urls, out_dir, quality,
                         download_audio_only, download_subs,
                         cookies_from_browser):
        """后台下载线程 —— 逐个 URL 调用 run_ytdlp"""
        self._download_summary = {
            'total': len(urls),
            'success': 0,
            'fail': 0,
            'premium_triggered': [],
            'cookie_source': cookies_from_browser,
            'video_details': [],
        }

        for i, url in enumerate(urls, 1):
            if self.stop_flag:
                self._log("\n用户停止下载", "fail")
                break

            cleaned = clean_url(url)
            platform = detect_platform(url)
            self._log(f"\n[{i}/{len(urls)}] [{platform}] {cleaned}", "accent")
            self.status_var.set(f"正在处理 {i}/{len(urls)}")

            try:
                run_ytdlp(
                    url=url,
                    out_dir=out_dir,
                    quality=quality,
                    download_audio_only=download_audio_only,
                    download_subs=download_subs,
                    cookies_from_browser=cookies_from_browser,
                    progress_cb=self._progress_hook,
                    done_cb=self._on_done,
                    yt_logger=self._YtLogger(self._log_gui),
                )
            except Exception as e:
                # ★ bug fix #3：任何未捕获异常都算失败
                self._log(f"  错误: {e}", "fail")

        self.after(0, self._all_done)

    # ---------- 回调 ----------

    def _on_done(self, success, msg, details):
        """【bug fix #3】真实反映下载结果——成功/失败都要准确计数"""
        if not hasattr(self, '_download_summary'):
            return

        if success:
            self._download_summary['success'] += 1
            self._log(f"  ✅ {msg}", "ok")
        else:
            self._download_summary['fail'] += 1
            self._log(f"  ❌ {msg}", "fail")

        if details:
            self._download_summary['video_details'].append(details)
            if details.get('premium_required'):
                q_label = details.get('attempted_qualities', ['?'])[0] if details.get('attempted_qualities') else '?'
                self._download_summary['premium_triggered'].append(q_label)

    def _progress_hook(self, d):
        if d.get('status') == 'downloading':
            try:
                pct = float(
                    d.get('_percent_str', '0').strip().rstrip('%')
                ) / 100
                self.after(0, lambda: self.progress.set(pct))
            except Exception:
                pass
        elif d.get('status') == 'finished':
            self.after(0, lambda: self.progress.set(0))

    def _all_done(self):
        s = self._download_summary
        self.is_downloading = False
        self.start_btn.configure(state="normal")
        self.stop_btn.configure(state="disabled")

        total = s['total']
        ok = s['success']
        fail = s['fail']

        # ★ bug fix #3：最终摘要真实反映结果
        self._log("")
        if ok == total:
            self._log(f"全部下载完成 ✅  成功 {ok}/{total}", "ok")
        elif fail == total:
            self._log(f"全部下载失败 ❌  成功 0/{total}（共 {fail} 个失败）", "fail")
        else:
            self._log(f"下载完成 ⚠️  成功 {ok}/{total}，失败 {fail}",
                      "warn")

        # 把 cookie 相关的错误分类汇总
        cookie_locked = sum(
            1 for d in s['video_details']
            if d.get('error_category') == 'cookie_db_locked'
        )
        cookie_invalid = sum(
            1 for d in s['video_details']
            if d.get('error_category') == 'cookie_invalid'
        )
        need_cookie = sum(
            1 for d in s['video_details']
            if d.get('error_category') == 'need_cookie'
        )

        advice_lines = []
        if cookie_locked:
            advice_lines.append(
                "• Cookie 数据库被浏览器锁定 — 请关闭 Edge/Chrome 后重试")
        if cookie_invalid:
            advice_lines.append(
                "• Cookie 已过期 — 请重新在浏览器登录抖音/B站后再导入")
        if need_cookie:
            advice_lines.append(
                "• 该视频需要 Cookie — 勾选「自动导入」并关闭浏览器")

        if advice_lines:
            self._log("\n💡 建议操作:", "warn")
            for line in advice_lines:
                self._log(f"  {line}", "warn")

        self.status_var.set(
            f"完成  |  成功 {ok}  失败 {fail}"
        )

        # 大会员弹窗
        if s['premium_triggered']:
            self._show_premium_dialog(s['premium_triggered'])

    def _show_premium_dialog(self, triggered):
        top = ctk.CTkToplevel(self)
        top.title("📝 大会员 / 登录提示")
        top.geometry("460x220+500+400")
        top.transient(self); top.lift()

        frame = ctk.CTkFrame(top, fg_color=COLOR_SURFACE2)
        frame.pack(fill=tk.BOTH, expand=True, padx=10, pady=10)

        ctk.CTkLabel(
            frame, text="⚠️ 检测到大会员 / 登录限制",
            font=ctk.CTkFont(size=14, weight="bold"),
            text_color=COLOR_WARN,
        ).pack(anchor=tk.W, padx=14, pady=(14, 6))

        ctk.CTkLabel(
            frame,
            text=(
                "以下画质因权限问题无法下载，已自动降级尝试：\n"
                + "、".join(triggered)
                + "\n\n如需下载这些画质，请：\n"
                "  ① 关闭浏览器\n"
                "  ② 勾选「自动从浏览器导入 Cookie」\n"
                "  ③ 确保浏览器已登录 B 站大会员账号"
            ),
            font=ctk.CTkFont(size=12),
            text_color=COLOR_TEXT_2, justify=tk.LEFT, wraplength=400,
        ).pack(anchor=tk.W, padx=14, pady=(0, 14))

        ctk.CTkButton(
            frame, text="知道了", width=100, height=32,
            fg_color=COLOR_ACCENT, hover_color=COLOR_ACCENT,
            text_color="#121419", command=top.destroy,
        ).pack(pady=10)

    # ---------- 日志 ----------

    def _log(self, msg, color="ok"):
        try:
            self.after(0, lambda: self._log_gui(msg, color))
        except Exception:
            pass

    def _log_gui(self, msg, color="ok"):
        try:
            self.log_text.insert(tk.END, msg + "\n", color)
            self.log_text.see(tk.END)
        except Exception:
            pass

    # ---------- yt-dlp 日志桥 ----------

    class _YtLogger:
        """把 yt-dlp 原始日志透传到 UI"""

        def __init__(self, log_gui_fn):
            self._log_gui = log_gui_fn

        def debug(self, msg):
            self._log_gui(f"  [yt-dlp] {msg}", "dim")

        def info(self, msg):
            self._log_gui(f"  [yt-dlp] {msg}", "dim")

        def warning(self, msg):
            self._log_gui(f"  [yt-dlp] WARNING: {msg}", "warn")

        def error(self, msg):
            self._log_gui(f"  ERROR  {msg}", "fail")

        def _log(self, msg, color="dim"):
            self._log_gui(msg, color)


# ==========================================================================
def main():
    app = VideoDownloaderApp()
    app.mainloop()


if __name__ == "__main__":
    main()
