#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
Cookie Scanner CLI for Electron
Usage: python scan_cookies.py [browser]
       python scan_cookies.py auto      (try all browsers)
Output: JSON to stdout
"""
import json, sys, os, sqlite3, base64, struct, time
from collections import defaultdict

try:
    import win32crypt
    from Cryptodome.Cipher import AES
except ImportError as e:
    print(json.dumps({"error": f"missing deps: {e}"}))
    sys.exit(1)

CACHE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "cookie_cache.json")

BROWSER_PATHS = {
    "chrome":   os.path.expandvars(r"%LOCALAPPDATA%\Google\Chrome\User Data"),
}

HIGH_VALUE_COOKIES = {
    ".bilibili.com":   ["SESSDATA", "bili_jct", "DedeUserID"],
    ".douyin.com":     ["ttwid", "sessionid", "sid_guard"],
    ".kuaishou.com":   ["did", "passport_csrf_token", "kuaishou_api_csrf_token", "sessionid", "sid_guard"],
    ".xiaohongshu.com": ["a1", "web_session", "webId", "gid", "customer-sso-cookie"],
    ".github.com":     ["sessionid", "logged_in"],
    ".weibo.com":      ["SUB", "SUBP"],
}
HIGH_VALUE_NAMES = set()
for names in HIGH_VALUE_COOKIES.values():
    HIGH_VALUE_NAMES.update(names)


# ============================================================
# DPAPI helpers
# ============================================================

def _dpapi_decrypt(bblob):
    """Try CryptUnprotectData on a DPAPI BLOB.
    DPAPI BLOB starts with DWORD version (4 bytes) + magic d08c9ddf.
    Some browsers prepend custom headers (DPAPI=5 bytes, APPB=8 bytes).
    """
    if not bblob:
        return None
    magic = b'\xd0\x8c\x9d\xdf'
    # Try every position where the full DPAPI BLOB could start
    # Full DPAPI BLOB = DWORD version (4) + magic (4) + rest
    # So if magic is at offset M, full BLOB starts at M-4
    for off in range(-4, len(bblob)):
        if off + 4 < 0: continue
        if off + 4 <= len(bblob) and bblob[off+4:off+8] == magic:
            try:
                result = win32crypt.CryptUnprotectData(bblob[off:], None, None, None, 0)[1]
                if len(result) > 0:
                    return result
            except Exception:
                pass
    # Also try scanning magic directly (some BLOBs have no version prefix before magic)
    for pos in range(0, len(bblob) - 4):
        if bblob[pos:pos+4] == magic:
            try:
                result = win32crypt.CryptUnprotectData(bblob[pos:], None, None, None, 0)[1]
                if len(result) > 0:
                    return result
            except Exception:
                pass
    return None


def _extract_all_keys_from_local_state(ls_json):
    """Extract ALL possible AES keys from Local State os_crypt section.
    Returns list of (key_source_name, key_bytes).
    """
    oc = ls_json.get("os_crypt", {})
    keys = []

    # 1. Classic encrypted_key (always works for v10 cookies)
    if "encrypted_key" in oc:
        try:
            raw = base64.b64decode(oc["encrypted_key"])
            key = _dpapi_decrypt(raw)
            if key and len(key) == 32:
                keys.append(("encrypted_key", key))
        except Exception:
            pass

    # 2. Edge v20: app_bound_encrypted_key (APPB prefix)
    for ek_name in ["app_bound_encrypted_key", "aster_app_bound_encrypted_key"]:
        if ek_name in oc:
            try:
                raw = base64.b64decode(oc[ek_name])
                # Skip APPB(4) + version(4) or just scan for DPAPI magic
                key = _dpapi_decrypt(raw)
                if key and len(key) == 32:
                    keys.append((ek_name, key))
            except Exception:
                pass

    return keys


# ============================================================
# Cookie DB scanning
# ============================================================

def _find_cookie_dbs(root_dir):
    """Find all Cookies SQLite DBs under a browser profile dir."""
    dbs = []
    # Chrome/Edge style: Default/Network/Cookies or Profile*/Network/Cookies
    for entry in os.listdir(root_dir):
        profile_path = os.path.join(root_dir, entry)
        if not os.path.isdir(profile_path):
            continue
        for candidate in [
            os.path.join(profile_path, "Network", "Cookies"),
            os.path.join(profile_path, "Cookies"),
        ]:
            if os.path.exists(candidate):
                dbs.append(candidate)
    return dbs


def _decrypt_cookie_with_keys(encrypted_value, keys):
    """Try decrypting one cookie with all available AES keys.
    Returns plaintext or None.
    """
    if not encrypted_value:
        return None

    prefix = encrypted_value[:3] if len(encrypted_value) >= 3 else b""

    if prefix in (b"v10", b"v11", b"v20", b"v21"):
        # AES-GCM encrypted
        ct = encrypted_value[3:]
        if len(ct) < 28:  # 12 nonce + 0 ct + 16 tag
            return None
        nonce, ciphertext, tag = ct[:12], ct[12:-16], ct[-16:]
        for keyname, key in keys:
            try:
                cipher = AES.new(key, AES.MODE_GCM, nonce=nonce)
                return cipher.decrypt_and_verify(ciphertext, tag)
            except Exception:
                continue
        return None
    else:
        # Pure DPAPI
        try:
            return win32crypt.CryptUnprotectData(encrypted_value, None, None, None, 0)[1]
        except Exception:
            return None


def scan_browser(browser_name):
    """Scan one browser. Returns dict with total/ok/fail/highValue/domains."""
    root = BROWSER_PATHS.get(browser_name)
    if not root or not os.path.isdir(root):
        return {"error": f"browser dir not found: {root}", "browser": browser_name}

    ls_path = os.path.join(root, "Local State")
    if not os.path.exists(ls_path):
        return {"error": "Local State missing", "browser": browser_name}

    # Chrome
    with open(ls_path, 'r', encoding='utf-8') as f:
        ls_json = json.load(f)

    aes_keys = _extract_all_keys_from_local_state(ls_json)
    if not aes_keys:
        return {"error": "failed to extract any AES key", "browser": browser_name}

    dbs = _find_cookie_dbs(root)
    if not dbs:
        return {"error": "no Cookies DB found", "browser": browser_name}

    # 本地 DPAPI + AES-GCM 扫描（Chrome v10 加密直接秒解）
    return _do_aes_scan(aes_keys, dbs, browser_name)


def _do_aes_scan(aes_keys, dbs, browser_name):
    domains = defaultdict(lambda: {"ok": [], "fail": 0})
    high_value = []
    hv_expires = []  # 所有高价值 cookie 的过期时间 (FILETIME)
    hv_expires_by_platform = defaultdict(list)  # 按平台分组
    all_cookies = []  # 完整 cookie 列表，用于导出 Netscape 格式
    total = ok_count = fail_count = 0

    import tempfile, shutil as _shutil
    tmp_files = []

    for db_path in dbs:
        try:
            # Chrome 可能有 WAL 锁，先 copy 到临时文件
            tmp_fd, tmp_path = tempfile.mkstemp(suffix='.cookiesdb')
            _shutil.copy2(db_path, tmp_path)
            os.close(tmp_fd)
            tmp_files.append(tmp_path)

            conn = sqlite3.connect(f"file:{tmp_path}?mode=ro", uri=True)
            cur = conn.cursor()
            cur.execute(
                "SELECT host_key, name, encrypted_value, path, expires_utc, is_secure "
                "FROM cookies WHERE encrypted_value IS NOT NULL AND LENGTH(encrypted_value) > 15"
            )
            for host_key, name, ev, path, expires_utc, is_secure in cur.fetchall():
                total += 1
                plain = _decrypt_cookie_with_keys(ev, aes_keys)
                if plain is not None:
                    ok_count += 1
                    plain_str = plain.decode("utf-8", errors="replace")
                    domains[host_key]["ok"].append({"name": name, "value": plain_str})
                    if name in HIGH_VALUE_NAMES:
                        platform = _detect_platform(host_key)
                        high_value.append({"platform": platform, "domain": host_key, "name": name, "value": plain_str[:80]})
                        if expires_utc and expires_utc > 0:
                            hv_expires.append(expires_utc)
                            hv_expires_by_platform[platform].append(expires_utc)
                    all_cookies.append({
                        "domain": host_key,
                        "path": path or "/",
                        "secure": bool(is_secure),
                        "expires_utc": expires_utc or 0,
                        "name": name,
                        "value": plain_str,
                    })
                else:
                    fail_count += 1
                    domains[host_key]["fail"] += 1
            conn.close()
        except Exception:
            continue

    # 清理临时文件
    for tf in tmp_files:
        try: os.unlink(tf)
        except: pass

    return _make_result(browser_name, aes_keys, total, ok_count, fail_count, high_value, domains, all_cookies, hv_expires, hv_expires_by_platform)


def _chrome_expires_to_unix(expires_utc):
    """Chrome cookies DB 的 expires_utc 转 Unix 秒。
    
    Chrome 旧版 (< ~v130): Windows FILETIME (100ns, UTC from 1601-01-01)
      Unix = ft / 1e7 - 11644473600      (ft 约 1e17 量级)
    Chrome 新版 (> ~v130): 1μs 精度，存本地时间
      Unix = ft / 1e6 - 11644473600      (ft 约 1.3e16 量级)
    """
    if not expires_utc or expires_utc <= 0:
        return 0
    OLD_THRESHOLD = 15_000_000_000_000_000  # 1.5 × 10^16，旧版 FILETIME 都大于这个
    if expires_utc > OLD_THRESHOLD:
        # 旧版 100ns FILETIME
        unix = int(expires_utc / 10_000_000 - 11644473600)
    elif expires_utc > 10**12:
        # 新版 1μs FILETIME (本地时间)
        unix = int(expires_utc / 1_000_000 - 11644473600)
    else:
        return int(expires_utc)  # 已经是 Unix 秒
    MIN_YEAR, MAX_YEAR = 946684800, 4102444800  # 2000~2100
    return unix if MIN_YEAR <= unix <= MAX_YEAR else 0


def _make_result(browser_name, aes_keys, total, ok_count, fail_count, high_value, domains, all_cookies=None, hv_expires=None, hv_expires_by_platform=None):
    import time as _time
    hv_platforms = set(h["platform"] for h in high_value)
    login_status = {
        "bilibili": "bilibili" in hv_platforms,
        "douyin":   "douyin"   in hv_platforms,
        "kuaishou":   "kuaishou" in hv_platforms,
        "xiaohongshu": "xiaohongshu" in hv_platforms,
        "github":     "github"     in hv_platforms,
    }

    # 导出 Netscape cookies.txt
    cookies_txt_path = None
    if all_cookies:
        cookies_txt_path = _write_netscape_txt(all_cookies)

    # 全局最早过期时间
    earliest_unix = None
    if hv_expires:
        earliest_ft = min(hv_expires)
        earliest_unix = _chrome_expires_to_unix(earliest_ft) or None

    # 按平台分别的最早过期时间
    earliest_by_platform = {}
    if hv_expires_by_platform:
        for plat, expires_list in hv_expires_by_platform.items():
            if expires_list:
                plat_min = _chrome_expires_to_unix(min(expires_list))
                if plat_min:
                    earliest_by_platform[plat] = plat_min

    result = {
        "browser": browser_name,
        "key_sources": [k[0] for k in aes_keys],
        "total": total, "ok": ok_count, "fail": fail_count,
        "hasLogin": any(login_status.values()),
        "loginStatus": login_status,
        "highValue": high_value,
        "domains": {d: {"ok_names": [c["name"] for c in v["ok"]], "fail": v["fail"], "ok_count": len(v["ok"])} for d, v in domains.items()},
        "importedAt": int(_time.time()),
        "earliestExpires": earliest_unix,
        "earliestExpiresByPlatform": earliest_by_platform,  # {"bilibili": 1810528030, "douyin": 1810000000}
    }
    if cookies_txt_path:
        result["cookiesTxt"] = cookies_txt_path
    return result


def _write_netscape_txt(all_cookies):
    """把完整 cookie 列表写成 Netscape cookies.txt 格式，返回文件路径。

    Netscape 格式（tab 分隔 7 列）:
        domain  include_subdomains  path  secure  expires  name  value
    domain 以 . 开头 = 包含子域名；include_subdomains 为 TRUE/FALSE。
    Chrome FILETIME → Unix 时间戳：(ft - 116444736000000000) / 10000000
    """
    try:
        out_path = os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "cookies_export.txt"
        )
        lines = ["# Netscape HTTP Cookie File"]
        for c in all_cookies:
            d = c.get("domain", "")
            path = c.get("path", "/")
            secure = c.get("secure", False)
            name = c.get("name", "")
            value = c.get("value", "")
            expires_utc = c.get("expires_utc", 0)

            # include_subdomains: domain 以 '.' 开头且不是最顶层域
            include = "TRUE" if (d.startswith(".") and d.count(".") >= 2) else "FALSE"

            # expires → Unix timestamp
            expires_utc = c.get("expires_utc", 0)
            if expires_utc and expires_utc > 0:
                unix = _chrome_expires_to_unix(expires_utc)
                if unix <= 0: unix = 0
            else:
                unix = 0  # session cookie

            sec = "TRUE" if secure else "FALSE"
            line = f"{d}\t{include}\t{path}\t{sec}\t{unix}\t{name}\t{value}"
            lines.append(line)

        with open(out_path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return out_path
    except Exception:
        return None


def _detect_platform(host):
    host = host.lower()
    if "bilibili" in host: return "bilibili"
    if "douyin" in host: return "douyin"
    if "kuaishou" in host: return "kuaishou"
    if "xiaohongshu" in host: return "xiaohongshu"
    if "github" in host: return "github"
    if "weibo" in host: return "weibo"
    return "other"


# ============================================================
# Cache management
# ============================================================

def _load_cache():
    if os.path.exists(CACHE_FILE):
        try:
            with open(CACHE_FILE, 'r', encoding='utf-8') as f:
                return json.load(f)
        except Exception:
            pass
    return None


def _save_cache(result):
    minimal = {
        "ts": int(time.time()),
        "browser": result.get("browser"),
        "ok": result.get("ok", 0),
        "total": result.get("total", 0),
        "hasLogin": result.get("hasLogin", False),
        "loginStatus": result.get("loginStatus", {}),
        "importedAt": result.get("importedAt"),
        "earliestExpires": result.get("earliestExpires"),
        "earliestExpiresByPlatform": result.get("earliestExpiresByPlatform", {}),
        "cookiesTxt": result.get("cookiesTxt"),
        "highValue": result.get("highValue", []),
    }
    try:
        with open(CACHE_FILE, 'w', encoding='utf-8') as f:
            json.dump(minimal, f, ensure_ascii=False, indent=2)
    except Exception:
        pass


# ============================================================
# Main entry
# ============================================================

def main():
    args = sys.argv[1:]
    target = args[0] if args else "chrome"  # 默认只扫 Chrome

    # 兼容：edge/chromium/firefox 统统重定向到 chrome
    if target in ("edge", "chromium", "firefox", "auto"):
        target = "chrome"

    if target.startswith("cookies.txt") or target.endswith(".txt"):
        txt_path = args[1] if len(args) > 1 else target
        print(_import_cookies_txt(txt_path))
        return

    result = scan_browser(target)
    if "error" not in result and result.get("ok", 0) > 0:
        _save_cache(result)
        result["cacheUsed"] = False
    else:
        cache = _load_cache()
        if cache and cache.get("ok", 0) > 0:
            cache["cacheUsed"] = True
            cache["warning"] = "live scan failed, showing cached"
            result = cache
    print(json.dumps(result, ensure_ascii=False))


def _import_cookies_txt(path):
    """Parse Netscape cookies.txt format."""
    if not os.path.exists(path):
        return json.dumps({"error": f"file not found: {path}"})
    domains = defaultdict(lambda: {"ok": [], "fail": 0})
    high_value = []
    total = ok_count = 0
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            parts = line.split('\t')
            if len(parts) < 7:
                continue
            total += 1
            domain = parts[0]
            name = parts[5]
            value = parts[6]
            ok_count += 1
            domains[domain]["ok"].append({"name": name, "value": value[:80]})
            if name in HIGH_VALUE_NAMES:
                high_value.append({
                    "platform": _detect_platform(domain),
                    "domain": domain, "name": name, "value": value[:80],
                })
    return json.dumps({
        "browser": "cookies.txt",
        "total": total, "ok": ok_count, "fail": 0,
        "highValue": high_value,
        "domains": {d: {"ok_names": [c["name"] for c in v["ok"]], "fail": 0, "ok_count": len(v["ok"])} for d, v in domains.items()},
        "cacheUsed": False,
    }, ensure_ascii=False)


if __name__ == "__main__":
    main()
